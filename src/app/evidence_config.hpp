#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/result.hpp"
#include "evidence/evidence_service.hpp"

namespace sentinel::app {

// Evidence runtime view of a validated site configuration: global evidence
// settings plus one context per enabled camera (effective evidence_fps,
// evidence settings after runtime_overrides, and privacy masks).
struct EvidenceRuntimeConfig {
  std::string site_name;
  std::string site_timezone = "UTC";
  sentinel::evidence::EvidenceSettings settings;
  std::vector<sentinel::evidence::CameraEvidenceContext> cameras;
};

// Extracts the evidence subset of a schema + semantic valid site config
// (Section 6.11 / 7.2). Missing optional fields take the locked defaults
// (pre 5 s, post 10 s, max clip 30 s, JPEG quality 82, max width 1280,
// overlay on, retention 30 days, 40 GB budget, 80/90% watermarks).
core::Result<EvidenceRuntimeConfig> parse_evidence_runtime_config(
    const nlohmann::json& document);

}  // namespace sentinel::app
