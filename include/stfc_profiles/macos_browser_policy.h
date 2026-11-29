#pragma once
#include "stfc_profiles/browser_launch.h"
#include <string_view>
namespace stfc::profiles {
// macOS effective preferences include managed policy. A storage override means
// the browser cannot honor this product's private user-data directory.
bool MacBrowserAllowsPrivateStore(std::string_view preference_domain);
// A disabled or unrecognized private-browsing policy must not turn the explicit
// shared-private experiment into an ordinary browser window. Missing defaults
// are accepted only when they are not reported as managed policy.
bool MacBrowserAllowsPrivateWindow(std::string_view preference_domain, BrowserApp app);
}
