#include "stfc_profiles/macos_browser_policy.h"
#include <CoreFoundation/CoreFoundation.h>
#include <cstdint>
namespace stfc::profiles {
bool MacBrowserAllowsPrivateStore(std::string_view preference_domain)
{
  const auto domain = CFStringCreateWithBytes(nullptr,
      reinterpret_cast<const UInt8*>(preference_domain.data()), preference_domain.size(), kCFStringEncodingUTF8, false);
  if (!domain) return false;
  const auto synced = CFPreferencesAppSynchronize(domain);
  const auto override = CFPreferencesCopyAppValue(CFSTR("UserDataDir"), domain);
  const auto forced = CFPreferencesAppValueIsForced(CFSTR("UserDataDir"), domain);
  if (override) CFRelease(override);
  CFRelease(domain);
  return synced && !override && !forced;
}
bool MacBrowserAllowsPrivateWindow(std::string_view preference_domain, BrowserApp app)
{
  CFStringRef key = nullptr;
  switch (app) {
    case BrowserApp::kChrome: key = CFSTR("IncognitoModeAvailability"); break;
    case BrowserApp::kEdge: key = CFSTR("InPrivateModeAvailability"); break;
    default: return false;
  }
  if (preference_domain.empty()) return false;
  const auto domain = CFStringCreateWithBytes(nullptr,
      reinterpret_cast<const UInt8*>(preference_domain.data()), preference_domain.size(), kCFStringEncodingUTF8, false);
  if (!domain) return false;
  const auto synced = CFPreferencesAppSynchronize(domain);
  const auto value = CFPreferencesCopyAppValue(key, domain);
  const auto forced = CFPreferencesAppValueIsForced(key, domain);
  CFRelease(domain);
  bool allowed = synced && !value && !forced;
  if (synced && value && CFGetTypeID(value) == CFNumberGetTypeID()) {
    const auto number = static_cast<CFNumberRef>(value);
    std::int64_t availability = -1;
    allowed = !CFNumberIsFloatType(number)
        && CFNumberGetValue(number, kCFNumberSInt64Type, &availability)
        && (availability == 0 || availability == 2);
  }
  if (value) CFRelease(value);
  return allowed;
}
}
