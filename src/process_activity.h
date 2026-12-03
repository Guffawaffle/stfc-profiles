#pragma once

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
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const auto& flag = arguments[i];
    if (flag == "-stfc-profile") {
      if (!id.empty() || i + 1 == arguments.size() || !ValidId(arguments[i + 1]))
        throw CatalogError("process_unobservable", "The profile launch selector could not be verified.");
      id = arguments[++i];
    } else if (flag == "-ccm" || flag == "-logFile" || flag == "--tracking_payload" || flag == "--xsolla-locale") {
      if (i + 1 == arguments.size())
        throw CatalogError("process_unobservable", "A game launch option has no value.");
      ++i; // Opaque values must not become profile selectors.
    } else if (flag.starts_with("-stfc-profile"))
      throw CatalogError("process_unobservable", "The profile launch selector is ambiguous.");
  }
  return id;
}

// KERN_PROCARGS2: native argc, executable path, NUL padding, then argc argv
// strings. Parse argv only; environment/apple strings after it are not inspected.
inline std::vector<std::string> MacActivityArguments(std::string_view bytes, std::string_view executable) {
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
  (void)take();
  while (offset < bytes.size() && bytes[offset] == '\0') ++offset;
  if (take() != executable)
    throw CatalogError("process_unobservable", "The game executable argument could not be verified.");
  std::vector<std::string> arguments;
  for (int i = 1; i < argc; ++i) arguments.emplace_back(take());
  return arguments;
}
} // namespace stfc::profiles::detail
