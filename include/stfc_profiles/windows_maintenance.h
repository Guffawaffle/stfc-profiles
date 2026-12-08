#pragma once

#if _WIN32
#include "maintenance.h"
#include "windows_launcher.h"
#include <optional>

namespace stfc::profiles {

// Shared reveal-only registration for a producer's native window. Kinds are
// 1..31 lowercase ASCII letters/digits/hyphens, such as "sessions" or "repair".
// Construct on the UI thread before creating a window. If Existing() is true,
// another same-kind view was shown and no new window should be created.
class WindowsMaintenancePresentation {
public:
  WindowsMaintenancePresentation(const std::filesystem::path& game_directory, std::string_view kind,
                                 std::string_view reveal_alias = {});
  ~WindowsMaintenancePresentation();
  WindowsMaintenancePresentation(const WindowsMaintenancePresentation&) = delete;
  WindowsMaintenancePresentation& operator=(const WindowsMaintenancePresentation&) = delete;
  bool Existing() const noexcept;
  // Attach after native controls are created, on their owning UI thread. Refit
  // is optional and runs only on explicit reveal; callbacks must not throw.
  // An alias uses the same identity and owned window. Its optional callback can
  // select a page without creating another view or authorizing an operation.
  void Attach(HWND window, std::function<void()> refit = {}, std::function<void()> presented = {},
              std::function<void()> alias_reveal = {});
  // Forward messages from the attached WndProc, including WM_NCDESTROY. A true
  // result means the reveal request was handled; return `result` to Windows.
  bool HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam, LRESULT& result);
  bool Present();
private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

bool ShowExistingWindowsMaintenanceView(const std::filesystem::path& game_directory, std::string_view kind,
                                        std::uint32_t expected_pid = 0, std::uint64_t expected_started = 0);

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
  // Opt in only after the player has already confirmed this update and automatic
  // reopening. The producer must authenticate this initiating
  // identity and supply accepted/apply/restart callbacks. Only the matching
  // sole ordinary session can skip review; reservation still revalidates it.
  // Unavailable automatic reopening, other plans and failures retain visible
  // review; a manual-start target never skips its warning and confirmation.
  std::optional<WindowsMaintenanceInitiatingSession> confirmed_ordinary_update;
  // UI-thread notification, once, after the review is observed visible. Must not
  // throw. It reports presentation only, never consent or installation custody.
  std::function<void()> presented;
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
  // Another view for this physical installation was shown; no callbacks ran.
  bool existing = false;
  bool accepted = false;
  bool applied = false;
  bool completed = false;
  std::string error;
  MaintenancePlan plan;
};

// Reveal-only request to a current-user maintenance view bound to the selected
// physical installation. Optional PID and creation time must be supplied together.
// Restores hidden/minimized/off-screen presentation; never confirms, installs,
// cancels, imports a restart plan, or takes over another controller's authority.
// False means no matching responsive view acknowledged visible presentation.
bool ShowExistingWindowsMaintenance(const std::filesystem::path& game_directory,
                                    std::uint32_t expected_pid = 0, std::uint64_t expected_started = 0);

// Blocking view. Normally opening it inspects sessions until the player confirms
// the displayed plan. An eligible confirmed_ordinary_update can reuse the prior
// update-and-reopen confirmation. Both paths reserve and revalidate before any
// close. Artwork remains owned by its module.
WindowsMaintenanceResult ShowWindowsMaintenance(const std::filesystem::path& root,
                                                const std::filesystem::path& game_directory,
                                                const WindowsMaintenanceOptions& options = {});

} // namespace stfc::profiles
#endif
