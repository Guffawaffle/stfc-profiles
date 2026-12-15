#pragma once

#if _WIN32
#include "windows_launcher.h"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace stfc::profiles {

// Producer-owned display data. A choice is opaque to the view and grants no
// package, installation or session authority. Narrow strings are UTF-8.
struct WindowsMaintenancePanelChoice {
  std::string key, label, notes, action_label, confirmation;
  bool selected = false;
  // Only published versions with actual notes offer the reader. Keep any
  // selection-specific guidance visible beside the action, including backups.
  bool published = true;
  std::string hint{};
};
struct WindowsMaintenancePanelSnapshot {
  std::string installed, details, backup_key, backup_confirmation;
  std::vector<WindowsMaintenancePanelChoice> choices;
  // A fixed secondary action remains reachable even without online choices.
  // Keys are opaque; the producer re-inspects any authority and owns consent.
  std::string secondary_action_label, secondary_action_key, secondary_action_confirmation;
  // Short, actionable text for the main page. Older producers can supply
  // details alone. The reader always retains the full inspection result.
  std::string summary{};
  bool warning = false;
};
struct WindowsMaintenancePanelRequest {
  bool include_prereleases = false;
};
struct WindowsMaintenancePanelOptions {
  std::wstring title = L"Update & repair", heading = L"Update & repair";
  // Explicit producer capability. The view only forwards the player's filter;
  // the producer owns release eligibility and all install/revalidation policy.
  bool supports_prerelease_filter = false;
  // These callbacks run on one owned worker. Inspection must preserve useful
  // offline state when optional choice discovery fails. Callbacks revalidate
  // their own authority; the view's copied keys and cancellation are advisory.
  std::function<WindowsMaintenancePanelSnapshot(const WindowsMaintenancePanelRequest &, const std::function<bool()> &)>
      inspect;
  std::function<std::string(const WindowsMaintenancePanelChoice &, const std::function<bool()> &)> install;
  std::function<std::string(std::string_view)> restore;
  // Composed launchers can put named backups in the version picker and reserve
  // this same footer slot for a producer-owned recovery action instead.
  bool show_restore_button = true;
  bool require_explicit_choice = false;
  std::function<std::string(std::string_view, const std::function<bool()> &)> secondary_action;
};

// Blocking standalone view using the same panel as the optional launcher page.
// Reopening selects/reveals an existing repair view for the physical game folder.
void ShowWindowsMaintenancePanel(const std::filesystem::path &game_directory,
                                 const WindowsMaintenancePanelOptions &options,
                                 const WindowsLauncherAppearance &appearance = {});

} // namespace stfc::profiles
#endif
