#pragma once

#if _WIN32
#include "maintenance.h"
#include "windows_launcher.h"
#include <optional>

namespace stfc::profiles {

struct WindowsMaintenanceInitiatingSession {
  std::uint32_t process_id = 0;
  std::uint64_t started = 0;
};

// Native presentation for the shared installation-session coordinator. The
// producer owns package verification/application and authenticates any handoff
// to a newly installed host. These callbacks run on the operation worker.
struct WindowsMaintenanceOptions {
  WindowsLauncherAppearance appearance;
  bool update = false;
  std::string target_label;
  // A valid update can install without the new runtime's optional reopen host.
  // Failed application may still recover through the original runtime.
  bool reopen_available = true;
  // Opt in only after the player has already confirmed this update and its
  // normal reopening choice. The producer must authenticate this initiating
  // identity and supply accepted/apply/restart callbacks. Only the matching
  // sole ordinary session can skip review; reservation still revalidates it.
  // All other plans and failures require the visible, explicit review flow.
  std::optional<WindowsMaintenanceInitiatingSession> confirmed_ordinary_update;
  // Called after explicit confirmation and reservation, before the first close.
  // A failure is terminal; the view never repeats an authenticated READY handoff.
  std::function<void(const MaintenancePlan&, bool reopen)> accepted;
  std::function<void(const InstallationLease&)> apply;
  // Outside the exclusive installation lease, even when reopen is unchecked.
  // Must be idempotent: recovery may retry it after a post-commit failure.
  std::function<void(MaintenanceCoordinator&, const MaintenanceProgress&)> after_apply;
  // Update producers use this to resume through the newly installed host. A
  // restart-only producer can omit it and use the shared sequential relaunch.
  std::function<void(MaintenanceCoordinator&, const MaintenanceProgress&, bool retry_failed_only)> restart;
};

struct WindowsMaintenanceResult {
  bool accepted = false;
  bool applied = false;
  bool completed = false;
  std::string error;
  MaintenancePlan plan;
};

// Blocking view. Opening it inspects sessions only; no game closes before the
// player confirms the displayed plan. Artwork remains owned by its module.
WindowsMaintenanceResult ShowWindowsMaintenance(const std::filesystem::path& root,
                                                const std::filesystem::path& game_directory,
                                                const WindowsMaintenanceOptions& options = {});

} // namespace stfc::profiles
#endif
