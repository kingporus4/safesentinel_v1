#pragma once

#include <string>
#include <string_view>

namespace sentinel::verify {

enum class Verdict {
  confirm,
  reject,
  unsure,
};

inline constexpr std::string_view to_string(Verdict verdict) noexcept {
  switch (verdict) {
    case Verdict::confirm: return "confirm";
    case Verdict::reject: return "reject";
    case Verdict::unsure: return "unsure";
  }
  return "unsure";
}

// Snapshot-only request (no clip), Section 6.10.
struct VerificationRequest {
  std::string event_id;
  std::string rule_name;
  std::string snapshot_jpeg;
  std::string prompt;
};

struct VerificationResult {
  Verdict verdict = Verdict::unsure;
  std::string reason;
  double confidence = 0.0;
};

// Optional VLM verification backend (off / async / gated modes, fail-open).
class IVerifier {
 public:
  virtual ~IVerifier() = default;
  IVerifier(const IVerifier&) = delete;
  IVerifier& operator=(const IVerifier&) = delete;

  [[nodiscard]] virtual VerificationResult verify(const VerificationRequest& request) = 0;

 protected:
  IVerifier() = default;
};

}  // namespace sentinel::verify
