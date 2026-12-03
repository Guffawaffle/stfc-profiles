#pragma once

#if _WIN32
#include <filesystem>
#include <functional>
#include <memory>

namespace stfc::profiles {
// A producer validates and retains its exact installed runtime under the
// installation exclusion. The launcher keeps that admission through readiness.
struct LauncherAdmission {
  virtual ~LauncherAdmission() = default;
};
void ShowWindowsLauncher(const std::filesystem::path& game_directory,
    std::function<std::unique_ptr<LauncherAdmission>()> admit_launch);
} // namespace stfc::profiles
#endif
