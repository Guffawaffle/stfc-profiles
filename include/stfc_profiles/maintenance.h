#pragma once

#include "installation.h"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace stfc::profiles {

// Immutable launch intent is admitted before closure; progress also carries
// bounded per-session diagnostics and replacement process identities.
inline constexpr std::size_t MaintenanceIntentByteLimit = 1024 * 1024;
inline constexpr std::size_t MaintenanceSnapshotByteLimit = 8 * 1024 * 1024;

// A row represents a live process from one physical installation, not an entry
// selected from the catalog. Empty profile_id means an ordinary launch.
struct MaintenanceSession {
  std::uint32_t process_id = 0;
  std::uint64_t started = 0;
  std::filesystem::path executable, working_directory;
  std::string profile_id, label;
  std::vector<std::string> arguments;
  std::string phase = "running", message;
  bool reopen = true;
  std::uint32_t restarted_process_id = 0;
  std::uint64_t restarted_started = 0;
  std::string working_directory_identity;
};
struct MaintenancePlan {
  std::filesystem::path game_directory;
  std::string physical_identity;
  std::vector<MaintenanceSession> sessions;
  std::string phase = "preview", message;
  std::string recovery_id;
};
struct MaintenanceRecoveryIntent {
  std::string id, phase, problem;
  std::size_t session_count = 0;
};
using MaintenanceProgress = std::function<void(const MaintenancePlan&)>;

// Explicitly confirmed session orchestration. No existing installation updater
// gains permission to close games merely by acquiring an InstallationLease.
class MaintenanceCoordinator {
public:
  MaintenanceCoordinator(const std::filesystem::path& root, const std::filesystem::path& game_directory);
  ~MaintenanceCoordinator();
  MaintenanceCoordinator(MaintenanceCoordinator&&) noexcept;
  MaintenanceCoordinator& operator=(MaintenanceCoordinator&&) noexcept;
  MaintenanceCoordinator(const MaintenanceCoordinator&) = delete;
  MaintenanceCoordinator& operator=(const MaintenanceCoordinator&) = delete;
  const MaintenancePlan& Plan() const noexcept;
  // Refresh before confirmation. After Reserve the captured set is immutable.
  void Refresh();
  void SetReopen(bool reopen);
  // A new, explicit recovery action may reopen stopped targets even when the
  // original update confirmation requested no automatic reopening.
  void SelectStoppedForReopen();
  void Reserve();
  bool Reserved() const noexcept;
  const std::string& Authorization() const noexcept;
  // Release coordination after the worker has finished; retain display results.
  void Release();
  void Close(const MaintenanceProgress& progress = {}, const std::atomic_bool* cancel = nullptr,
             std::chrono::seconds timeout = std::chrono::seconds(60));
  void WithStoppedInstallation(const std::function<void(const InstallationLease&)>& action,
                               const MaintenanceProgress& progress = {});
  void Restart(const MaintenanceProgress& progress = {}, bool retry_failed_only = false);
  // This is bounded restart intent, not a runnable command line or authority.
  // A trusted producer must authenticate its transport and reservation owner.
  std::string ExportPlan() const;
  void ImportPlan(std::string_view serialized);
  // The confirmed original controller may display authenticated continuation
  // results without writing its older snapshot over the continuation's durable
  // progress. The continuation retains intent before reporting each result.
  void ImportContinuationResult(std::string_view serialized);
  // Only a producer-authenticated continuation may join a still-live owner's
  // reservation. The original coordinator must outlive this continuation.
  void AdoptContinuation(std::string_view authorization);
  // Retained intent is authenticated local data, never shutdown authority.
  // Review observes live identities; confirmation reserves a fresh reopen-only
  // operation. A changed preview requires another review, and live rows stay live.
  std::vector<MaintenanceRecoveryIntent> InterruptedReopenIntents() const;
  void ReviewInterruptedReopen(std::string_view recovery_id);
  void ReserveReopenRecovery();
  void DiscardInterruptedReopen(std::string_view recovery_id);

private:
  void ImportPlanImpl(std::string_view serialized, bool retain);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Child-only authorization is supplied explicitly by the coordinator's launch
// adapter. Ordinary startup remains ordinary and never claims profile readiness.
std::string MaintenanceAuthorizationFromEnvironment();
// Fresh global observation for stopped-profile repair, without trusting catalog
// receipts or any profile's selected/preferred installation. Unknown live game
// identity/arguments fail closed. This grants no process-control permission.
bool ProfileRequestedByLiveProcess(std::string_view id);
#if _WIN32
// Read-only processes for the current Windows user in one explicit physical
// installation. Profile IDs describe argv requests; callers must match live
// catalog receipts before treating them as admitted named sessions.
std::vector<MaintenanceSession> ObserveInstallationSessions(const std::filesystem::path& root,
                                                           const std::filesystem::path& game_directory);
std::vector<wchar_t> MaintenanceChildEnvironment(std::string_view authorization);
#endif

namespace detail {
// A short admission guard serializes the reservation with new installation
// admissions. Existing session lifetime leases are separate and can drain.
class MaintenanceAdmission {
public:
  MaintenanceAdmission(const std::filesystem::path& game_directory, std::string_view authorization);
  ~MaintenanceAdmission();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
#if _WIN32
std::filesystem::path InitializeMaintenanceCatalog();
std::vector<wchar_t> MaintenanceChildEnvironment(std::string_view authorization);
void SignalMaintenanceAdmission(std::string_view authorization);
#endif
} // namespace detail
} // namespace stfc::profiles
