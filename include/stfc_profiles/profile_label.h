#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace stfc::profiles {

struct ProfileLabelResult {
  bool changed = false;
  std::string warning;
};

// Derived, informational files only. metadata.json remains the profile authority.
// Names must be valid UTF-8 with 1..48 Unicode scalars, as in catalog metadata.
// Unsafe filename characters and long byte sequences receive a safe spelling.
std::filesystem::path ProfileLabelFilename(std::string_view display_name);

// Call under the catalog's mutation lock, after metadata has committed. Failures
// are advisory and must be surfaced by the caller as labelWarning. Only the new
// filename and the explicitly supplied previous name are considered. No existing
// foreign file is overwritten; a failed rename keeps the prior marker intact.
ProfileLabelResult UpdateProfileLabel(const std::filesystem::path& directory,
                                     std::string_view profile_id, std::string_view display_name,
                                     std::string_view previous_name = {});

} // namespace stfc::profiles
