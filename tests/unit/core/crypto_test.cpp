#include "core/crypto.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sentinel::core::crypto {
namespace {

std::vector<std::uint8_t> bytes_of(std::string_view text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

TEST(CryptoTest, InitializesIdempotently) {
  EXPECT_TRUE(ensure_initialized().ok());
  EXPECT_TRUE(ensure_initialized().ok());
}

TEST(CryptoTest, RandomDataDiffersAndFillsBuffers) {
  auto first = random_hex(16);
  auto second = random_hex(16);
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(first.value().size(), 32U);
  EXPECT_NE(first.value(), second.value());

  auto empty = random_bytes(0);
  ASSERT_TRUE(empty.ok());
  EXPECT_TRUE(empty.value().empty());

  std::array<std::uint8_t, 8> buffer{};
  ASSERT_TRUE(fill_random(buffer).ok());
  const auto hex = random_hex(8);
  ASSERT_TRUE(hex.ok());
  EXPECT_NE(to_hex(buffer), hex.value());  // 2^-64 collision; sanity only
}

TEST(CryptoTest, HexRoundTripAndValidation) {
  const std::vector<std::uint8_t> data = {0x00, 0x0f, 0xa5, 0xff, 0x10};
  EXPECT_EQ(to_hex(data), "000fa5ff10");

  auto decoded = from_hex("000fa5ff10");
  ASSERT_TRUE(decoded.ok());
  EXPECT_EQ(decoded.value(), data);

  auto upper = from_hex("000FA5FF10");
  ASSERT_TRUE(upper.ok());
  EXPECT_EQ(upper.value(), data);

  auto empty = from_hex("");
  ASSERT_TRUE(empty.ok());
  EXPECT_TRUE(empty.value().empty());

  EXPECT_FALSE(from_hex("abc").ok());
  EXPECT_FALSE(from_hex("zz").ok());
  EXPECT_FALSE(from_hex("0g").ok());
}

TEST(CryptoTest, Sha256KnownVectors) {
  EXPECT_EQ(sha256_hex(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(sha256_hex("abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const std::string long_input =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  EXPECT_EQ(sha256_hex(long_input),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  const std::vector<std::uint8_t> binary = {'a', 'b', 'c'};
  EXPECT_EQ(sha256_hex(binary), sha256_hex("abc"));
}

TEST(CryptoTest, HmacSha256Rfc4231Vectors) {
  // RFC 4231 test case 1.
  const std::vector<std::uint8_t> key1(20, 0x0b);
  EXPECT_EQ(hmac_sha256_hex(key1, bytes_of("Hi There")),
            "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

  // RFC 4231 test case 2.
  EXPECT_EQ(hmac_sha256_hex("Jefe", "what do ya want for nothing?"),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

TEST(CryptoTest, ConstantTimeComparison) {
  const std::vector<std::uint8_t> a = {1, 2, 3, 4};
  const std::vector<std::uint8_t> b = {1, 2, 3, 4};
  const std::vector<std::uint8_t> c = {1, 2, 3, 5};
  const std::vector<std::uint8_t> d = {1, 2, 3};
  EXPECT_TRUE(constant_time_equal(a, b));
  EXPECT_FALSE(constant_time_equal(a, c));
  EXPECT_FALSE(constant_time_equal(a, d));
  EXPECT_TRUE(constant_time_equal({}, {}));
}

TEST(CryptoTest, Argon2idHashesAndVerifies) {
  // Fast parameters for the bulk of tests; default params have their own test below.
  const Argon2idParams fast{64ULL * 1024ULL, 1, 1};
  auto hashed = hash_password("correct horse battery staple", fast);
  ASSERT_TRUE(hashed.ok()) << hashed.error().describe();
  const std::string& encoded = hashed.value();

  EXPECT_EQ(encoded.rfind("$argon2id$v=19$m=64,t=1,p=1$", 0), 0U);
  EXPECT_TRUE(is_valid_password_hash(encoded));

  auto good = verify_password("correct horse battery staple", encoded);
  ASSERT_TRUE(good.ok());
  EXPECT_TRUE(good.value());

  auto bad = verify_password("wrong password", encoded);
  ASSERT_TRUE(bad.ok());
  EXPECT_FALSE(bad.value());

  auto empty = verify_password("", encoded);
  ASSERT_TRUE(empty.ok());
  EXPECT_FALSE(empty.value());

  // Re-hashing the same password must use a fresh salt.
  auto again = hash_password("correct horse battery staple", fast);
  ASSERT_TRUE(again.ok());
  EXPECT_NE(again.value(), encoded);
}

TEST(CryptoTest, Argon2idRejectsMalformedAndHostileHashes) {
  const Argon2idParams fast{64ULL * 1024ULL, 1, 1};
  auto hashed = hash_password("secret", fast);
  ASSERT_TRUE(hashed.ok());
  const std::string encoded = hashed.value();

  EXPECT_FALSE(is_valid_password_hash(""));
  EXPECT_FALSE(is_valid_password_hash("not-a-hash"));
  EXPECT_FALSE(is_valid_password_hash("$argon2i$v=19$m=64,t=1,p=1$c2FsdA$aGFzaA"));
  EXPECT_FALSE(is_valid_password_hash("$argon2id$v=18$m=64,t=1,p=1$c2FsdA$aGFzaA"));
  EXPECT_FALSE(is_valid_password_hash("$argon2id$v=19$m=64,t=1$c2FsdA$aGFzaA"));
  EXPECT_FALSE(is_valid_password_hash("$argon2id$v=19$m=64,t=1,p=1$short$aGFzaA"));
  EXPECT_FALSE(is_valid_password_hash("$argon2id$v=19$m=64,t=1,p=1$c2FsdA$short"));

  // A crafted hash must not be able to request gigabytes of memory or high iterations.
  std::string hostile = encoded;
  hostile.replace(hostile.find("m=64"), 4, "m=999999999");
  auto hostile_result = verify_password("secret", hostile);
  EXPECT_FALSE(hostile_result.ok());
  if (!hostile_result.ok()) {
    EXPECT_EQ(hostile_result.error().code, ErrorCode::validation_error);
  }

  std::string parallel = encoded;
  parallel.replace(parallel.find("p=1"), 3, "p=4");
  EXPECT_FALSE(verify_password("secret", parallel).ok());

  std::string tampered = encoded;
  tampered.back() = (tampered.back() == 'A') ? 'B' : 'A';
  auto tampered_result = verify_password("secret", tampered);
  // Either the tampered digest no longer matches, or base64 decoding fails.
  if (tampered_result.ok()) {
    EXPECT_FALSE(tampered_result.value());
  }
}

TEST(CryptoTest, Argon2idDefaultParamsMatchLockedPolicy) {
  auto hashed = hash_password("pilot-password-123");
  ASSERT_TRUE(hashed.ok()) << hashed.error().describe();
  EXPECT_EQ(hashed.value().rfind("$argon2id$v=19$m=65536,t=3,p=1$", 0), 0U);

  auto verified = verify_password("pilot-password-123", hashed.value());
  ASSERT_TRUE(verified.ok());
  EXPECT_TRUE(verified.value());
}

TEST(CryptoTest, Argon2idRejectsInvalidParameters) {
  EXPECT_FALSE(hash_password("x", Argon2idParams{64ULL * 1024ULL, 1, 2}).ok());
  EXPECT_FALSE(hash_password("x", Argon2idParams{100, 1, 1}).ok());
  EXPECT_FALSE(hash_password("x", Argon2idParams{64ULL * 1024ULL, 0, 1}).ok());
  EXPECT_FALSE(hash_password("x", Argon2idParams{64ULL * 1024ULL, 1000, 1}).ok());
}

TEST(CryptoTest, AesGcmEncryptsDecryptsAndAuthenticates) {
  if (!AesGcmKey::is_available()) {
    GTEST_SKIP() << "AES-256-GCM hardware acceleration unavailable on this CPU";
  }
  const AesGcmKey key = AesGcmKey::generate();
  const std::string message = "webhook secret: supers3cret-value";
  const std::string aad = "secrets.enc:v1";

  auto encrypted = aes256_gcm_encrypt(key, bytes_of(message), bytes_of(aad));
  ASSERT_TRUE(encrypted.ok()) << encrypted.error().describe();
  EXPECT_EQ(encrypted.value().ciphertext.size(), message.size() + 16U);

  auto decrypted = aes256_gcm_decrypt(key, encrypted.value(), bytes_of(aad));
  ASSERT_TRUE(decrypted.ok()) << decrypted.error().describe();
  EXPECT_EQ(std::string(decrypted.value().begin(), decrypted.value().end()), message);
}

TEST(CryptoTest, AesGcmHandlesEmptyPlaintextAndAad) {
  if (!AesGcmKey::is_available()) {
    GTEST_SKIP() << "AES-256-GCM hardware acceleration unavailable on this CPU";
  }
  const AesGcmKey key = AesGcmKey::generate();
  auto encrypted = aes256_gcm_encrypt(key, {});
  ASSERT_TRUE(encrypted.ok());
  EXPECT_EQ(encrypted.value().ciphertext.size(), 16U);
  auto decrypted = aes256_gcm_decrypt(key, encrypted.value());
  ASSERT_TRUE(decrypted.ok());
  EXPECT_TRUE(decrypted.value().empty());
}

TEST(CryptoTest, AesGcmRejectsTamperingWrongKeyAndAad) {
  if (!AesGcmKey::is_available()) {
    GTEST_SKIP() << "AES-256-GCM hardware acceleration unavailable on this CPU";
  }
  const AesGcmKey key = AesGcmKey::generate();
  const AesGcmKey other_key = AesGcmKey::generate();
  auto encrypted = aes256_gcm_encrypt(key, bytes_of("payload"), bytes_of("aad"));
  ASSERT_TRUE(encrypted.ok());

  auto wrong_key = aes256_gcm_decrypt(other_key, encrypted.value(), bytes_of("aad"));
  ASSERT_FALSE(wrong_key.ok());
  EXPECT_EQ(wrong_key.error().code, ErrorCode::crypto_error);

  auto wrong_aad = aes256_gcm_decrypt(key, encrypted.value(), bytes_of("other"));
  ASSERT_FALSE(wrong_aad.ok());

  EncryptedData tampered = encrypted.value();
  tampered.ciphertext.front() ^= 0x01U;
  auto tampered_result = aes256_gcm_decrypt(key, tampered, bytes_of("aad"));
  ASSERT_FALSE(tampered_result.ok());

  EncryptedData bad_nonce = encrypted.value();
  bad_nonce.nonce.front() ^= 0x01U;
  auto bad_nonce_result = aes256_gcm_decrypt(key, bad_nonce, bytes_of("aad"));
  ASSERT_FALSE(bad_nonce_result.ok());

  EncryptedData short_ciphertext;
  short_ciphertext.nonce = encrypted.value().nonce;
  short_ciphertext.ciphertext.assign(4, 0);
  auto short_result = aes256_gcm_decrypt(key, short_ciphertext, bytes_of("aad"));
  ASSERT_FALSE(short_result.ok());
  EXPECT_EQ(short_result.error().code, ErrorCode::invalid_argument);
}

TEST(CryptoTest, AesGcmUsesFreshNonces) {
  if (!AesGcmKey::is_available()) {
    GTEST_SKIP() << "AES-256-GCM hardware acceleration unavailable on this CPU";
  }
  const AesGcmKey key = AesGcmKey::generate();
  auto first = aes256_gcm_encrypt(key, bytes_of("same"));
  auto second = aes256_gcm_encrypt(key, bytes_of("same"));
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  EXPECT_NE(first.value().nonce, second.value().nonce);
  EXPECT_NE(first.value().ciphertext, second.value().ciphertext);
}

TEST(CryptoTest, AesGcmKeyParsingValidatesLength) {
  auto generated = AesGcmKey::generate();
  auto from_hex = AesGcmKey::from_hex(to_hex(generated.bytes()));
  ASSERT_TRUE(from_hex.ok());
  EXPECT_EQ(to_hex(from_hex.value().bytes()), to_hex(generated.bytes()));

  auto from_bytes = AesGcmKey::from_bytes(generated.bytes());
  ASSERT_TRUE(from_bytes.ok());
  EXPECT_EQ(to_hex(from_bytes.value().bytes()), to_hex(generated.bytes()));

  EXPECT_FALSE(AesGcmKey::from_bytes(std::array<std::uint8_t, 16>{}).ok());
  EXPECT_FALSE(AesGcmKey::from_hex("abcd").ok());
  EXPECT_FALSE(AesGcmKey::from_hex("not-hex").ok());
}

}  // namespace
}  // namespace sentinel::core::crypto
