#pragma once

#if _WIN32
#include <Windows.h>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace stfc::profiles {
struct WindowsMaintenancePanelOptions;
enum class WindowsLauncherPage { Play, Mod };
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

struct WindowsInterruptedReopen {
  std::string id, problem;
  std::size_t running = 0, total = 0;
};
// Inspect the latest unfinished group for this installation. The ID can open
// its fresh review, but it grants no authority to reopen or close anything.
WindowsInterruptedReopen InspectWindowsInterruptedReopen(const std::filesystem::path& game_directory);
std::string ShowWindowsInterruptedReopen(const std::filesystem::path& game_directory, std::string_view id,
                                         const std::function<bool()>& cancelled = {}, HWND owner = nullptr);

void ShowWindowsLauncher(const std::filesystem::path& game_directory,
                         std::function<std::unique_ptr<LauncherAdmission>()> admit_launch,
                         const WindowsLauncherAppearance& appearance = {},
                         const WindowsMaintenancePanelOptions* maintenance = nullptr,
                         WindowsLauncherPage initial_page = WindowsLauncherPage::Play);
} // namespace stfc::profiles
#endif
