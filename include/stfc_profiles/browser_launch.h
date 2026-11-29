#pragma once
#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace stfc::profiles {
enum class BrowserApp { kChrome, kEdge };
enum class BrowserMode { kIsolated, kIncognitoTest };
struct BrowserLaunchOptions {
  BrowserApp app;
  BrowserMode mode = BrowserMode::kIsolated;
};

inline std::string_view BrowserAppToken(BrowserApp app)
{
  switch (app) {
    case BrowserApp::kChrome: return "chrome";
    case BrowserApp::kEdge: return "edge";
  }
  throw std::invalid_argument("unsupported sign-in browser");
}
inline std::string_view BrowserModeToken(BrowserMode mode)
{
  switch (mode) {
    case BrowserMode::kIsolated: return "isolated";
    case BrowserMode::kIncognitoTest: return "incognito-test";
  }
  throw std::invalid_argument("unsupported sign-in browser mode");
}
inline std::optional<BrowserLaunchOptions> ParseBrowserLaunchOptions(
    std::optional<std::string_view> browser, std::optional<std::string_view> mode)
{
  if (!browser) {
    if (mode) throw std::invalid_argument("browser mode requires an explicit browser");
    return std::nullopt;
  }
  BrowserLaunchOptions result;
  if (*browser == "chrome") result.app = BrowserApp::kChrome;
  else if (*browser == "edge") result.app = BrowserApp::kEdge;
  else throw std::invalid_argument("browser must be chrome or edge");
  if (mode) {
    if (*mode == "isolated") result.mode = BrowserMode::kIsolated;
    else if (*mode == "incognito-test") result.mode = BrowserMode::kIncognitoTest;
    else throw std::invalid_argument("browser mode must be isolated or incognito-test");
  }
  return result;
}

// Only these explicit game arguments select sign-in behavior. Environment,
// catalog metadata and the current system default cannot change a live session.
inline std::optional<BrowserLaunchOptions> ParseBrowserLaunchArguments(
    std::span<const std::string_view> arguments)
{
  std::optional<std::string_view> browser, mode;
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const auto flag = arguments[i];
    if (flag != "-stfc-profile-browser" && flag != "-stfc-profile-browser-mode") continue;
    auto& value = flag == "-stfc-profile-browser" ? browser : mode;
    if (value) throw std::invalid_argument("duplicate profile browser argument");
    if (++i == arguments.size()) throw std::invalid_argument("profile browser argument requires a value");
    value = arguments[i];
  }
  return ParseBrowserLaunchOptions(browser, mode);
}

inline std::string_view BrowserApplicationPath(BrowserApp app)
{
  switch (app) {
    case BrowserApp::kChrome: return "/Applications/Google Chrome.app";
    case BrowserApp::kEdge: return "/Applications/Microsoft Edge.app";
  }
  throw std::invalid_argument("unsupported sign-in browser");
}
inline std::string_view BrowserExecutablePath(BrowserApp app)
{
  switch (app) {
    case BrowserApp::kChrome: return "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";
    case BrowserApp::kEdge: return "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge";
  }
  throw std::invalid_argument("unsupported sign-in browser");
}
inline std::string_view BrowserPreferenceDomain(BrowserApp app)
{
  switch (app) {
    case BrowserApp::kChrome: return "com.google.Chrome";
    case BrowserApp::kEdge: return "com.microsoft.Edge";
  }
  throw std::invalid_argument("unsupported sign-in browser");
}
inline std::string_view BrowserDataDirectoryName(BrowserApp app)
{
  switch (app) {
    case BrowserApp::kChrome: return "browser-chrome";
    case BrowserApp::kEdge: return "browser-edge";
  }
  throw std::invalid_argument("unsupported sign-in browser");
}
inline std::string_view BrowserPrivateSwitch(BrowserApp app)
{
  switch (app) {
    case BrowserApp::kChrome: return "--incognito";
    case BrowserApp::kEdge: return "--inprivate";
  }
  throw std::invalid_argument("unsupported sign-in browser");
}
template<class Character> inline bool IsSafeBrowserUrl(std::basic_string_view<Character> url)
{
  constexpr char prefix[] = "https://";
  if (url.size() < sizeof(prefix) - 1 || url.size() > 16384) return false;
  for (std::size_t i = 0; i < sizeof(prefix) - 1; ++i)
    if (url[i] != static_cast<Character>(prefix[i])) return false;
  for (auto ch : url)
    if (ch == Character{} || ch == Character('"') || ch <= Character(' ') || ch > Character(127)) return false;
  return true;
}
inline bool IsSafeBrowserUrl(std::string_view url) { return IsSafeBrowserUrl<char>(url); }
inline bool IsSafeBrowserUrl(std::u16string_view url) { return IsSafeBrowserUrl<char16_t>(url); }

// A pure argument seam: shared-private testing deliberately asks LaunchServices
// to use the usual browser session. It has no custom store or process ownership.
inline std::vector<std::string> BuildMacBrowserCommand(const BrowserLaunchOptions& options,
    const std::filesystem::path& profile_directory, std::string_view url)
{
  if (!IsSafeBrowserUrl(url)) throw std::invalid_argument("invalid sign-in browser URL");
  BrowserModeToken(options.mode); // Reject invalid enum values before selecting behavior.
  if (options.mode == BrowserMode::kIncognitoTest)
    return {"/usr/bin/open", "-n", "-a", std::string(BrowserApplicationPath(options.app)), "--args",
            std::string(BrowserPrivateSwitch(options.app)), std::string(url)};
  const auto data = profile_directory / BrowserDataDirectoryName(options.app);
  return {std::string(BrowserExecutablePath(options.app)), "--user-data-dir=" + data.string(),
          "--no-first-run", "--disable-background-mode", "--new-window", std::string(url)};
}
} // namespace stfc::profiles
