// Test-only helper executable used by the media process-boundary tests.
//
// Generic modes exercise ChildProcess (stdin/stdout/stderr pipes, exit codes,
// timeouts, large streams). The `fake-child` mode speaks the SSFR wire
// protocol and emulates media-child behaviour selected by the
// `--input fake://<scenario>` argument that ProcessFfmpegSource passes.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

constexpr std::size_t kWireHeaderBytes = 48;

void set_binary_stdio() {
#ifdef _WIN32
  (void)_setmode(_fileno(stdout), _O_BINARY);
  (void)_setmode(_fileno(stderr), _O_BINARY);
  (void)_setmode(_fileno(stdin), _O_BINARY);
#endif
}

void put_u16(std::uint8_t* out, std::uint16_t value) {
  out[0] = static_cast<std::uint8_t>(value & 0xffu);
  out[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

void put_u32(std::uint8_t* out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
  }
}

void put_u64(std::uint8_t* out, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    out[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
  }
}

void write_all(std::FILE* file, const void* data, std::size_t size) {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::size_t offset = 0;
  while (offset < size) {
    const std::size_t written = std::fwrite(bytes + offset, 1, size - offset, file);
    if (written == 0) {
      break;
    }
    offset += written;
  }
  std::fflush(file);
}

void write_stdout(const void* data, std::size_t size) { write_all(stdout, data, size); }

void write_stderr_text(const std::string& text) { write_all(stderr, text.data(), text.size()); }

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

std::string find_arg(int argc, char** argv, const std::string& name) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (name == argv[i]) {
      return argv[i + 1];
    }
  }
  return {};
}

std::uint32_t parse_dim(const std::string& text, std::uint32_t fallback) {
  if (text.empty()) {
    return fallback;
  }
  const long value = std::strtol(text.c_str(), nullptr, 10);
  if (value <= 0 || value > 4096) {
    return fallback;
  }
  return static_cast<std::uint32_t>(value);
}

void emit_wire_header(std::uint64_t seq, std::int64_t pts_ms, std::uint32_t width,
                      std::uint32_t height, std::uint32_t payload_bytes) {
  std::array<std::uint8_t, kWireHeaderBytes> header{};
  std::memcpy(header.data(), "SSFR", 4);
  put_u16(header.data() + 4, 1);
  put_u16(header.data() + 6, 1);
  put_u64(header.data() + 8, seq);
  put_u64(header.data() + 16, static_cast<std::uint64_t>(pts_ms));
  put_u64(header.data() + 24, 0);
  put_u32(header.data() + 32, width);
  put_u32(header.data() + 36, height);
  put_u32(header.data() + 40, payload_bytes);
  put_u32(header.data() + 44, 0);
  write_stdout(header.data(), header.size());
}

void emit_frame(std::uint64_t seq, std::int64_t pts_ms, std::uint32_t width,
                std::uint32_t height, std::uint8_t fill_offset) {
  const std::size_t payload_size =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3;
  emit_wire_header(seq, pts_ms, width, height, static_cast<std::uint32_t>(payload_size));
  std::vector<std::uint8_t> payload(payload_size);
  for (std::size_t i = 0; i < payload_size; ++i) {
    payload[i] = static_cast<std::uint8_t>((i + fill_offset) % 251);
  }
  write_stdout(payload.data(), payload.size());
}

int run_fake_child(int argc, char** argv) {
  const std::string input = find_arg(argc, argv, "--input");
  std::string scenario = input;
  const std::string prefix = "fake://";
  if (scenario.rfind(prefix, 0) == 0) {
    scenario = scenario.substr(prefix.size());
  }
  const std::size_t query = scenario.find('?');
  if (query != std::string::npos) {
    scenario.resize(query);
  }
  const std::uint32_t width = parse_dim(find_arg(argc, argv, "--width"), 64);
  const std::uint32_t height = parse_dim(find_arg(argc, argv, "--height"), 48);

  if (scenario == "ok") {
    for (std::uint64_t i = 0; i < 4; ++i) {
      emit_frame(i, static_cast<std::int64_t>(i) * 100, width, height,
                 static_cast<std::uint8_t>((i * 13 + 4) % 251));
    }
    return 0;
  }
  if (scenario == "slow") {
    for (std::uint64_t i = 0; i < 6; ++i) {
      emit_frame(i, static_cast<std::int64_t>(i) * 100, width, height, 3);
      sleep_ms(50);
    }
    return 0;
  }
  if (scenario == "repeat") {
    for (std::uint64_t seq = 0;; ++seq) {
      emit_frame(seq, static_cast<std::int64_t>(seq) * 40, width, height, 5);
      sleep_ms(30);
    }
  }
  if (scenario == "auth") {
    write_stderr_text("SMEDIA event=auth message=method DESCRIBE failed: 401 Unauthorized\n");
    return 3;
  }
  if (scenario == "auth-raw") {
    write_stderr_text("[rtsp @ 0x0] method DESCRIBE failed: 403 Forbidden\n");
    return 3;
  }
  if (scenario == "auth-secret") {
    write_stderr_text(
        "SMEDIA event=auth message=rtsp://admin:hunter2@10.0.0.5/live 401 Unauthorized\n");
    return 3;
  }
  if (scenario == "stall") {
    sleep_ms(60000);
    return 0;
  }
  if (scenario == "stall-after-one") {
    emit_frame(0, 0, width, height, 4);
    sleep_ms(60000);
    return 0;
  }
  if (scenario == "crash") {
    emit_frame(0, 0, width, height, 4);
    return 5;
  }
  if (scenario == "crash-stderr") {
    write_stderr_text("Connection refused\n");
    return 1;
  }
  if (scenario == "decode-errors") {
    for (int i = 0; i < 60; ++i) {
      write_stderr_text("SMEDIA event=decode_error message=corrupt packet\n");
    }
    sleep_ms(60000);
    return 0;
  }
  if (scenario == "decode-errors-then-ok") {
    for (int i = 0; i < 10; ++i) {
      write_stderr_text("SMEDIA event=decode_error message=corrupt packet\n");
    }
    for (std::uint64_t i = 0; i < 2; ++i) {
      emit_frame(i, static_cast<std::int64_t>(i) * 100, width, height, 2);
    }
    return 0;
  }
  if (scenario == "bad-header") {
    std::array<std::uint8_t, kWireHeaderBytes> garbage{};
    garbage.fill('X');
    write_stdout(garbage.data(), garbage.size());
    sleep_ms(60000);
    return 0;
  }
  if (scenario == "oversize-header") {
    emit_wire_header(0, 0, 5000, 100, 5000u * 100u * 3u);
    sleep_ms(60000);
    return 0;
  }
  if (scenario == "truncated-header") {
    std::array<std::uint8_t, kWireHeaderBytes> header{};
    std::memcpy(header.data(), "SSFR", 4);
    put_u16(header.data() + 4, 1);
    put_u16(header.data() + 6, 1);
    write_stdout(header.data(), 20);
    sleep_ms(60000);
    return 0;
  }
  write_stderr_text("SMEDIA event=fatal message=unknown fake scenario\n");
  return 2;
}

}  // namespace

int main(int argc, char** argv) {
  set_binary_stdio();
  if (argc < 2) {
    write_stderr_text("usage: sentinel-child-test-helper <mode> ...\n");
    return 64;
  }
  const std::string mode = argv[1];
  if (!mode.empty() && mode[0] == '-') {
    // Invoked directly by ProcessFfmpegSource with --input fake://<scenario> ...
    return run_fake_child(argc, argv);
  }
  if (mode == "exit") {
    return argc >= 3 ? std::atoi(argv[2]) : 0;
  }
  if (mode == "emit") {
    for (int i = 2; i < argc; ++i) {
      write_stdout(argv[i], std::strlen(argv[i]));
    }
    return 0;
  }
  if (mode == "stderr") {
    for (int i = 2; i < argc; ++i) {
      write_stderr_text(argv[i]);
    }
    return 0;
  }
  if (mode == "sleep") {
    sleep_ms(argc >= 3 ? std::atoi(argv[2]) : 0);
    return 0;
  }
  if (mode == "cat") {
    std::array<std::uint8_t, 4096> buffer{};
    for (;;) {
      const std::size_t got = std::fread(buffer.data(), 1, buffer.size(), stdin);
      if (got == 0) {
        break;
      }
      write_stdout(buffer.data(), got);
    }
    return 0;
  }
  if (mode == "flood") {
    const std::size_t total =
        argc >= 3 ? static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10)) : 0;
    std::vector<std::uint8_t> chunk(4096);
    for (std::size_t offset = 0; offset < total;) {
      const std::size_t n = std::min(chunk.size(), total - offset);
      for (std::size_t i = 0; i < n; ++i) {
        chunk[i] = static_cast<std::uint8_t>((offset + i) % 251);
      }
      write_stdout(chunk.data(), n);
      offset += n;
    }
    return 0;
  }
  if (mode == "fake-child") {
    return run_fake_child(argc, argv);
  }
  write_stderr_text("unknown mode\n");
  return 64;
}
