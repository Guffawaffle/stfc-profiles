#pragma once
#include "stfc_profiles/browser_launch.h"
#include <filesystem>
#include <string_view>
#include <sys/types.h>

namespace stfc::profiles::detail {
// File inspection never loads the runtime into the coordinator.
bool HasMacLaunchContract(const std::filesystem::path& library);
bool HasMacBrowserContract(const std::filesystem::path& library);
void CheckMacLoaderEntitlements(const std::filesystem::path& executable);
// Starts normally. The catalog owner holds the shared admission barrier across
// creation/publication, so launcher death cannot leave a suspended game behind.
pid_t SpawnMacProfile(const std::filesystem::path& executable,
                              const std::filesystem::path& library, std::string_view id,
                              const std::filesystem::path& log,
                              std::optional<BrowserLaunchOptions> browser = std::nullopt);
}
