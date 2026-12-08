#pragma once

#if _WIN32
#include <Windows.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace stfc::profiles {
struct WindowsMaintenancePanelOptions;
// A producer validates and retains its exact installed runtime under the
// installation exclusion. The launcher keeps that admission through readiness.
struct LauncherAdmission {
  virtual ~LauncherAdmission() = default;
};
// Producer-owned artwork and identity. Resource handles remain owned by their
// module for the duration of this blocking view; the shared adapter owns no branding.
struct WindowsLauncherAppearance {
  HINSTANCE icon_module = nullptr;
  int icon_resource = 0;
  std::wstring app_user_model_id;
};
// Recovery stays in the shared owner and remains reachable without successful
// catalog enumeration or a launch-ready game installation.
void ShowWindowsProfileRecovery(const std::filesystem::path& game_directory, HWND owner = nullptr);
void ShowWindowsLauncher(const std::filesystem::path& game_directory,
                         std::function<std::unique_ptr<LauncherAdmission>()> admit_launch,
                         const WindowsLauncherAppearance& appearance = {},
                         const WindowsMaintenancePanelOptions* maintenance = nullptr);
} // namespace stfc::profiles
#endif
