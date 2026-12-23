#pragma once
#include "stfc_profiles/windows_launcher.h"

namespace stfc::profiles::windows_ui {
// Keep Explorer outside the disposable picker's catalog and game fixtures.
using FolderOpener = void (*)(const std::filesystem::path&);
void RunPicker(const std::filesystem::path& game, std::function<std::unique_ptr<LauncherAdmission>()> admit,
               const WindowsLauncherAppearance& appearance, const WindowsMaintenancePanelOptions* maintenance,
               WindowsLauncherPage initial_page, FolderOpener open_folder);
} // namespace stfc::profiles::windows_ui
