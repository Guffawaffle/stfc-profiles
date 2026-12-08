#pragma once

#include "stfc_profiles/catalog.h"
#include "stfc_profiles/maintenance.h"
#include <nlohmann/json.hpp>

namespace stfc::profiles::detail {
inline constexpr std::size_t MaintenanceDiagnosticByteLimit = 4096;

inline nlohmann::json EncodeMaintenancePlan(const MaintenancePlan& plan) {
  const auto path_text = [](const std::filesystem::path& path) {
    const auto bytes = path.u8string();
    return std::string(bytes.begin(), bytes.end());
  };
  auto rows = nlohmann::json::array();
  for (const auto& row : plan.sessions)
    rows.push_back({{"processId", row.process_id},
                    {"started", row.started},
                    {"executable", path_text(row.executable)},
                    {"workingDirectory", path_text(row.working_directory)},
                    {"profileId", row.profile_id},
                    {"label", row.label},
                    {"arguments", row.arguments},
                    {"phase", row.phase},
                    {"message", row.message},
                    {"reopen", row.reopen},
                    {"restartedProcessId", row.restarted_process_id},
                    {"restartedStarted", row.restarted_started},
                    {"workingDirectoryIdentity", row.working_directory_identity}});
  return {{"schema", "stfc-profiles-maintenance/v1"},
          {"gameDirectory", path_text(plan.game_directory)},
          {"physicalIdentity", plan.physical_identity},
          {"sessions", rows},
          {"phase", plan.phase},
          {"recoveryId", plan.recovery_id},
          {"message", plan.message}};
}

inline void CheckMaintenanceIntentCapacity(const MaintenancePlan& plan) {
  auto intent = EncodeMaintenancePlan(plan);
  intent["phase"] = "";
  intent["message"] = "";
  for (auto& row : intent["sessions"]) {
    row["phase"] = "";
    row["message"] = "";
    row["restartedProcessId"] = 0;
    row["restartedStarted"] = 0;
  }
  if (intent.dump().size() > MaintenanceIntentByteLimit)
    throw CatalogError("size_limit", "The restart plan is too large. Reduce the session set before confirming.");
}

inline std::string SerializeMaintenancePlan(const MaintenancePlan& plan) {
  auto text = EncodeMaintenancePlan(plan).dump();
  if (text.size() > MaintenanceSnapshotByteLimit)
    throw CatalogError("size_limit", "The restart result exceeds its size limit.");
  return text;
}

// Existing import semantics bound diagnostics to 4096 UTF-8 bytes. Preserve
// that bound for local exception text too, including Unicode path errors.
inline std::string MaintenanceDiagnostic(std::string_view message) {
  using Json = nlohmann::json;
  auto text =
      Json::parse(Json(std::string(message)).dump(-1, ' ', false, Json::error_handler_t::replace)).get<std::string>();
  if (text.size() > MaintenanceDiagnosticByteLimit) {
    auto end = MaintenanceDiagnosticByteLimit - 3;
    while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
      --end;
    text.resize(end);
    text += "...";
  }
  return text;
}
} // namespace stfc::profiles::detail
