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
};
struct WindowsMaintenancePanelSnapshot {
  std::string installed, details, backup_key, backup_confirmation;
  std::vector<WindowsMaintenancePanelChoice> choices;
};
struct WindowsMaintenancePanelOptions {
  std::wstring title = L"Update & repair", heading = L"Update & repair";
  // These callbacks run on one owned worker. Inspection must preserve useful
  // offline state when optional choice discovery fails. Callbacks revalidate
  // their own authority; the view's copied keys and cancellation are advisory.
  std::function<WindowsMaintenancePanelSnapshot(const std::function<bool()> &)> inspect;
  std::function<std::string(const WindowsMaintenancePanelChoice &, const std::function<bool()> &)> install;
  std::function<std::string(std::string_view)> restore;
};

// Blocking standalone view using the same panel as the optional launcher page.
// Reopening selects/reveals an existing repair view for the physical game folder.
void ShowWindowsMaintenancePanel(const std::filesystem::path &game_directory,
                                 const WindowsMaintenancePanelOptions &options,
                                 const WindowsLauncherAppearance &appearance = {});

} // namespace stfc::profiles
#endif
