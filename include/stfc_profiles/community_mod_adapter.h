#pragma once
#include "stfc_profiles/prefs_store.h"
#include <filesystem>
#include <string_view>

namespace stfc::profiles::community_mod {
// A named host owns one early initializer. Its lease stays live for the entire
// game process. Ordinary launches invoke none of these functions.
void InstallProcessAdmission(std::string_view id);
void PrepareProfile(const std::filesystem::path& root, std::string_view id,
                    ProfileOpenMode mode, SessionLease& lease);
// Installs every required preference/browser hook, persists first-use data,
// then marks this exact session ready. Any failure terminates before login.
void InstallProfileHooks();
// Shared by both distributions; isolated mode retains BrowserLease until the
// browser has finished using the profile directory. macOS incognito-test only
// acknowledges the ordinary browser opener; no browser isolation is claimed.
bool LaunchIsolatedBrowser(const std::filesystem::path& root, std::string_view id,
                           std::u16string_view url);
} // namespace stfc::profiles::community_mod
