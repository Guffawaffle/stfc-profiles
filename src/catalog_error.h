#pragma once

#include "stfc_profiles/catalog.h"
#include <cerrno>
#include <nlohmann/json.hpp>

namespace stfc::profiles::detail {

template <typename Operation>
ProcessInspectionDiagnostic::Call CaptureProcessCall(Operation&& operation)
{
  errno = 0;
  const int result = operation();
  const int error = errno;
  return {result, error};
}

inline nlohmann::json CatalogErrorJson(const CatalogError& error)
{
  nlohmann::json output{{"code", error.Code()}, {"message", error.what()}};
  if (const auto& evidence = error.ProcessDiagnostic()) {
    auto call = [](const ProcessInspectionDiagnostic::Call& value) {
      return nlohmann::json{{"result", value.result}, {"errno", value.error}};
    };
    auto info = call(evidence->proc_pidinfo);
    info["expectedBytes"] = evidence->expected_info_bytes;
    nlohmann::json diagnostic{{"schemaVersion", 1}, {"platform", "macos"},
        {"stage", evidence->stage}, {"processId", evidence->process_id}, {"procPidinfo", std::move(info)}};
    if (evidence->kill) diagnostic["kill"] = call(*evidence->kill);
    if (evidence->proc_pidpath) diagnostic["procPidpath"] = call(*evidence->proc_pidpath);
    output["diagnostics"] = std::move(diagnostic);
  }
  return output;
}

} // namespace stfc::profiles::detail
