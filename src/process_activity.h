#pragma once

#include "stfc_profiles/browser_launch.h"
#include "stfc_profiles/catalog.h"
#include "stfc_profiles/identity.h"
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace stfc::profiles::detail {
inline std::string ActivityProfile(const std::vector<std::string>& arguments) {
  if (arguments.size() > 256)
    throw CatalogError("process_unobservable", "The game argument list exceeds the observation limit.");
  std::string id;
  std::optional<std::string_view> browser, browser_mode;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const auto& flag = arguments[i];
    if (flag == "-stfc-profile") {
      if (!id.empty() || i + 1 == arguments.size() || !ValidId(arguments[i + 1]))
        throw CatalogError("process_unobservable", "The profile launch selector could not be verified.");
      id = arguments[++i];
    } else if (flag == "-stfc-profile-browser" || flag == "-stfc-profile-browser-mode") {
      auto& value = flag == "-stfc-profile-browser" ? browser : browser_mode;
      if (value || i + 1 == arguments.size())
        throw CatalogError("process_unobservable", "The profile browser argument could not be verified.");
      value = arguments[++i];
    } else if (flag == "-ccm" || flag == "-logFile" || flag == "--tracking_payload" || flag == "--xsolla-locale") {
      if (i + 1 == arguments.size())
        throw CatalogError("process_unobservable", "A game launch option has no value.");
      if (arguments[++i] == "-stfc-profile")
        throw CatalogError("process_unobservable", "A launch option conflicts with the profile selector.");
    } else if (flag.starts_with("-stfc-profile"))
      throw CatalogError("process_unobservable", "The profile launch selector is ambiguous.");
  }
  if (browser || browser_mode) {
    if (id.empty()) throw CatalogError("process_unobservable", "A profile browser requires a named profile.");
    (void)ParseBrowserLaunchOptions(browser, browser_mode);
  }
  return id;
}

// KERN_PROCARGS2: native argc, executable path, NUL padding, then argc argv
// strings. Parse argv only; environment/apple strings after it are not inspected.
inline std::vector<std::string> MacActivityArguments(std::string_view bytes) {
  int argc = 0;
  if (bytes.size() < sizeof(argc))
    throw CatalogError("process_unobservable", "The game argument header is incomplete.");
  std::memcpy(&argc, bytes.data(), sizeof(argc));
  if (argc < 1 || argc > 257)
    throw CatalogError("process_unobservable", "The game argument count is invalid.");
  std::size_t offset = sizeof(argc);
  const auto take = [&]() {
    const auto end = bytes.find('\0', offset);
    if (end == bytes.npos)
      throw CatalogError("process_unobservable", "The game argument list is incomplete.");
    const auto value = bytes.substr(offset, end - offset);
    offset = end + 1;
    return value;
  };
  if (take().empty())
    throw CatalogError("process_unobservable", "The saved game executable path is empty.");
  // XNU pads the saved executable path to the target's pointer size. The
  // stripped executable_path= prefix is 16 bytes, so it does not affect 64-bit alignment.
  constexpr std::size_t alignment = 8;
  const auto path_size = offset - sizeof(argc);
  const auto padding = (alignment - path_size % alignment) % alignment;
  if (padding > bytes.size() - offset || bytes.substr(offset, padding).find_first_not_of('\0') != bytes.npos)
    throw CatalogError("process_unobservable", "The game argument alignment is invalid.");
  offset += padding;
  // argv[0] can be an alias or an empty label. The caller verifies the live image separately.
  (void)take();
  std::vector<std::string> arguments;
  for (int i = 1; i < argc; ++i) arguments.emplace_back(take());
  return arguments;
}
} // namespace stfc::profiles::detail
