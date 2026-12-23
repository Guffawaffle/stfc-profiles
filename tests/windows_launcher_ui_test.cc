// Exercise the production picker with a disposable catalog sink. No real
// catalog, game process, preferences, or installation contents are accessed.
#include "stfc_profiles/windows_launcher.h"
#include "stfc_profiles/windows_maintenance_panel.h"
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/catalog.h"
#include "../adapters/windows_launcher/layout.h"
#include "../adapters/windows_launcher/picker.h"
#include <Windows.h>
#include <gdiplus.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <array>
#include <cstdio>
#include <future>
#include <iostream>
#include <initializer_list>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>
#include "windows_maintenance_panel_test_support.h"

namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;
constexpr char ordinary_id[] = "11111111111111111111111111111111";
constexpr char stopped_id[] = "22222222222222222222222222222222";
constexpr char running_id[] = "33333333333333333333333333333333";
constexpr char managed_id[] = "44444444444444444444444444444444";
enum class Managed { Absent, Active, Archived };
std::atomic<Managed> managed = Managed::Absent;
std::atomic_int opened = 0, archived_reads = 0, changes = 0;
std::atomic_bool stale_selection = false, fail_folder = false;
std::atomic<DWORD> ui_thread = 0;
std::atomic_int requests = 0, admissions = 0, launches = 0, reply_mode = 0;
std::atomic_int quiet_requests = 0, default_requests = 0, active_requests = 0;
std::atomic_int ordinary_activity = 0;
std::atomic_bool externally_running = true;
std::atomic_bool inspecting = false, allow_inspection = false, launched = false;
std::atomic_bool pause_refresh = false, refresh_waiting = false, allow_refresh = false;
std::atomic_int recovery_inspections = 0, recovery_attempts = 0,
                recovery_applied = 0;
std::atomic_bool recovery_diagnostic_only = false, hold_recovery = false,
                 recovery_waiting = false, allow_recovery = false,
                 stale_recovery = false;
std::mutex recovery_request_mutex;
Json recovery_request;
std::string expected_game = "C:/fixture/game";
void Require(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}
template <class Predicate> void Wait(Predicate&& predicate, const char* message = "picker fixture timed out") {
  for (int attempt = 0; attempt != 400; ++attempt) {
    if (predicate())
      return;
    std::this_thread::sleep_for(20ms);
  }
  throw std::runtime_error(message);
}
std::string LongName() {
  std::string name;
  for (int i = 0; i != 40; ++i)
    name += "\xe6\x98\x9f";
  return name;
}
std::string LongError() {
  std::string error = "Long picker diagnostic: ";
  for (int i = 0; i != 36; ++i)
    error += "Keep the profile data and retry loading. Unicode \xe6\x98\x9f stays readable. ";
  return error;
}
std::wstring Text(HWND control) {
  std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
  text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
  return text;
}
void Capture(HWND window, const wchar_t* variable = L"STFC_UI_FIXTURE_CAPTURE") {
  wchar_t path[32768]{};
  const auto length = GetEnvironmentVariableW(variable, path, 32768);
  if (!length)
    return;
  Require(length < 32768, "fixture capture path is too long");
  struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {
      if (previous)
        SetThreadDpiAwarenessContext(previous);
    }
  } dpi;
  Gdiplus::GdiplusStartupInput input;
  ULONG_PTR token = 0;
  Require(Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok, "fixture capture could not initialize");
  struct Shutdown {
    ULONG_PTR token;
    ~Shutdown() { Gdiplus::GdiplusShutdown(token); }
  } shutdown{token};
  struct Surface {
    HWND window;
    HDC screen = nullptr, memory = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ previous = nullptr;
    ~Surface() {
      if (memory && previous)
        SelectObject(memory, previous);
      if (bitmap)
        DeleteObject(bitmap);
      if (memory)
        DeleteDC(memory);
      if (screen)
        ReleaseDC(window, screen);
    }
  } surface{window};
  RECT rect{};
  Require(GetWindowRect(window, &rect), "fixture capture bounds unavailable");
  surface.screen = GetDC(window);
  surface.memory = CreateCompatibleDC(surface.screen);
  surface.bitmap = CreateCompatibleBitmap(surface.screen, rect.right - rect.left, rect.bottom - rect.top);
  Require(surface.screen && surface.memory && surface.bitmap, "fixture capture allocation failed");
  surface.previous = SelectObject(surface.memory, surface.bitmap);
  Require(PrintWindow(window, surface.memory, 0), "fixture capture could not render the window");
  SelectObject(surface.memory, surface.previous);
  surface.previous = nullptr;
  UINT count = 0, bytes = 0;
  Gdiplus::GetImageEncodersSize(&count, &bytes);
  std::vector<BYTE> codecs(bytes);
  Require(bytes && Gdiplus::GetImageEncoders(count, bytes, reinterpret_cast<Gdiplus::ImageCodecInfo*>(codecs.data())) ==
                       Gdiplus::Ok,
          "fixture capture encoder unavailable");
  for (UINT index = 0; index != count; ++index) {
    const auto& codec = reinterpret_cast<Gdiplus::ImageCodecInfo*>(codecs.data())[index];
    if (std::wstring_view(codec.MimeType) != L"image/png")
      continue;
    Gdiplus::Bitmap image(surface.bitmap, nullptr);
    Require(image.Save(path, &codec.Clsid, nullptr) == Gdiplus::Ok, "fixture capture could not save PNG");
    return;
  }
  throw std::runtime_error("fixture PNG encoder unavailable");
}
void ScrollableDiagnostic(HWND control) {
  Require(SendMessageW(control, EM_GETLINECOUNT, 0, 0) > 3, "long diagnostic did not expose multiple lines");
  SendMessageW(control, EM_LINESCROLL, 0, -32767);
  Require(SendMessageW(control, EM_GETFIRSTVISIBLELINE, 0, 0) == 0, "diagnostic could not return to its first line");
  SendMessageW(control, EM_SCROLL, SB_PAGEDOWN, 0);
  Require(SendMessageW(control, EM_GETFIRSTVISIBLELINE, 0, 0) > 0,
          "native scrolling could not read the long diagnostic");
}
HWND Focused() {
  GUITHREADINFO info{sizeof(info)};
  Require(GetGUIThreadInfo(ui_thread.load(), &info), "fixture focus state unavailable");
  return info.hwndFocus;
}
void Focus(HWND control) {
  const auto caller = GetCurrentThreadId(), target = ui_thread.load();
  Require(AttachThreadInput(caller, target, TRUE), "fixture could not attach its own UI input queue");
  SetFocus(control);
  const auto focused = GetFocus();
  AttachThreadInput(caller, target, FALSE);
  Require(focused == control, "fixture could not focus its own control");
}
void TabTo(HWND window, HWND target) {
  for (int attempt = 0; attempt != 12; ++attempt) {
    const auto current = Focused();
    if (current == target)
      return;
    Require(current != nullptr, "fixture lost keyboard focus");
    const auto failure =
        "native Tab navigation did not change focus from control " + std::to_string(GetDlgCtrlID(current));
    PostMessageW(current, WM_KEYDOWN, VK_TAB, 0);
    Wait([&] { return Focused() != current; }, failure.c_str());
  }
  Require(Focused() == target, "native Tab navigation did not reach the primary action");
}
struct Geometry {
  RECT outer{}, client{};
  std::map<HWND, RECT> controls;
};
bool Equal(const RECT& a, const RECT& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
Geometry Bounds(HWND window) {
  struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {
      if (previous)
        SetThreadDpiAwarenessContext(previous);
    }
  } dpi_scope;
  Geometry geometry;
  Require(GetWindowRect(window, &geometry.outer) && GetClientRect(window, &geometry.client),
          "picker bounds were unavailable");
  EnumChildWindows(
      window,
      [](HWND child, LPARAM value) -> BOOL {
        auto& geometry = *reinterpret_cast<Geometry*>(value);
        RECT rect{};
        if (!GetWindowRect(child, &rect))
          return FALSE;
        geometry.controls.emplace(child, rect);
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&geometry));
  return geometry;
}
void Unshifted(HWND window, const Geometry& expected) {
  const auto actual = Bounds(window);
  Require(Equal(expected.outer, actual.outer) && Equal(expected.client, actual.client),
          "picker state changed the window size or position");
  Require(expected.controls.size() == actual.controls.size(), "picker state inserted or removed a layout control");
  for (const int id : {103, 104, 105, 106})
    Require((GetWindowLongPtrW(GetDlgItem(window, id), GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
            "picker button style changed during native dialog navigation or a state transition");
  for (const auto& [control, rect] : expected.controls) {
    const auto found = actual.controls.find(control);
    if (found == actual.controls.end() || !Equal(rect, found->second)) {
      wchar_t kind[80]{};
      GetClassNameW(control, kind, 80);
      std::wcerr << L"Moved picker control " << GetDlgCtrlID(control) << L" (" << kind << L"): " << rect.left << L","
                 << rect.top << L"," << rect.right << L"," << rect.bottom;
      if (found != actual.controls.end())
        std::wcerr << L" -> " << found->second.left << L"," << found->second.top << L"," << found->second.right << L","
                   << found->second.bottom;
      std::wcerr << L'\n';
      throw std::runtime_error("picker state moved or resized a control");
    }
  }
}
void FitsCurrentWorkArea(HWND window, std::initializer_list<int> controls) {
  struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {
      if (previous)
        SetThreadDpiAwarenessContext(previous);
    }
  } dpi_scope;
  MONITORINFO monitor{sizeof(monitor)};
  RECT outer{}, client{};
  Require(GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
              GetWindowRect(window, &outer) && GetClientRect(window, &client),
          "native work-area bounds unavailable");
  Require(outer.left >= monitor.rcWork.left && outer.top >= monitor.rcWork.top && outer.right <= monitor.rcWork.right &&
              outer.bottom <= monitor.rcWork.bottom,
          "fitted native window extends outside the current work area");
  MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&client), 2);
  for (const auto id : controls) {
    RECT control{};
    Require(GetWindowRect(GetDlgItem(window, id), &control), "native footer/status control unavailable");
    Require(control.left >= client.left && control.top >= client.top && control.right <= client.right &&
                control.bottom <= client.bottom,
            "fitted native window clips a footer/status/control rectangle");
  }
}
void CopyableInstallationFooter(HWND window) {
  const auto path = GetDlgItem(window, 112), primary = GetDlgItem(window, 103);
  wchar_t kind[32]{};
  GetClassNameW(path, kind, 32);
  const auto style = GetWindowLongPtrW(path, GWL_STYLE);
  Require(std::wstring_view(kind) == L"Edit" && (style & ES_READONLY) && (style & ES_AUTOHSCROLL) &&
              (style & WS_TABSTOP) && Text(path) == std::filesystem::path(expected_game).native(),
          "picker installation footer is not a copyable read-only native text field");
  Require(GetNextDlgTabItem(window, primary, FALSE) == path,
          "picker installation footer does not follow the primary action in Tab order");
  Focus(primary);
  TabTo(window, path);
  SendMessageW(path, EM_SETSEL, 0, -1);
  DWORD start = 0, end = 0;
  SendMessageW(path, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  Require(start == 0 && end == Text(path).size(), "picker installation path cannot be selected for copying");
  SendMessageW(path, EM_SETSEL, 0, 0);
  struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {
      if (previous)
        SetThreadDpiAwarenessContext(previous);
    }
  } dpi_scope;
  const auto dpi = GetDpiForWindow(window);
  RECT client{}, footer{};
  GetClientRect(window, &client);
  GetWindowRect(path, &footer);
  MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&footer), 2);
  Require(footer.left == MulDiv(24, dpi, 96) && footer.top == client.bottom - MulDiv(24, dpi, 96) &&
              footer.right == client.right - MulDiv(24, dpi, 96) && footer.bottom == client.bottom - MulDiv(8, dpi, 96),
          "picker installation path is not in the shared bottom footer slot");
  for (const int id : {103, 106}) {
    RECT action{};
    GetWindowRect(GetDlgItem(window, id), &action);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&action), 2);
    Require(action.bottom <= footer.top, "picker action overlaps the installation footer");
  }
}
void PresentationEventsStayFixed(HWND window, const Geometry& expected) {
  SendMessageW(window, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
  Unshifted(window, expected);
  struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() {
      if (previous)
        SetThreadDpiAwarenessContext(previous);
    }
  };
  {
    DpiScope dpi_scope;
    RECT suggested{};
    Require(GetWindowRect(window, &suggested), "current-DPI bounds unavailable");
    const auto dpi = GetDpiForWindow(window);
    Require(dpi != 0, "current window DPI unavailable");
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
  }
  Unshifted(window, expected);
  WINDOWPOS unchanged{window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE};
  SendMessageW(window, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&unchanged));
  Unshifted(window, expected);
}
void RejectedDpiKeepsPresentation(HWND window, const Geometry& expected) {
  std::map<HWND, HFONT> fonts;
  for (const auto& [control, rect] : expected.controls) {
    const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    if (font)
      fonts.emplace(control, font);
  }
  Require(!fonts.empty(), "picker fixture did not expose native fonts");
  {
    struct DpiScope {
      DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      ~DpiScope() {
        if (previous)
          SetThreadDpiAwarenessContext(previous);
      }
    } dpi_scope;
    RECT suggested{};
    Require(GetWindowRect(window, &suggested), "rejected-DPI bounds unavailable");
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(60000, 60000), reinterpret_cast<LPARAM>(&suggested));
  }
  Unshifted(window, expected);
  for (const auto& [control, font] : fonts) {
    LOGFONTW description{};
    Require(reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)) == font &&
                GetObjectW(font, sizeof(description), &description) == sizeof(description),
            "rejected picker DPI transition replaced or invalidated a live control font");
  }
  Require(Text(GetDlgItem(window, 107)).find(L"display scale") != std::wstring::npos,
          "rejected picker DPI transition did not explain the unsupported display scale");
}
void SameDpiMonitorMoves(HWND window, const Geometry& expected) {
  {
    struct DpiScope {
      DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
      ~DpiScope() {
        if (previous)
          SetThreadDpiAwarenessContext(previous);
      }
    } dpi_scope;
    std::vector<HMONITOR> monitors;
    Require(EnumDisplayMonitors(
                nullptr, nullptr,
                [](HMONITOR monitor, HDC, LPRECT, LPARAM value) -> BOOL {
                  reinterpret_cast<std::vector<HMONITOR>*>(value)->push_back(monitor);
                  return TRUE;
                },
                reinterpret_cast<LPARAM>(&monitors)),
            "fixture monitor inventory unavailable");
    const auto initial_monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    const auto dpi = GetDpiForWindow(window);
    RECT original{};
    Require(GetWindowRect(window, &original), "fixture restore bounds unavailable");
    int checked = 0;
    for (const auto monitor : monitors) {
      if (monitor == initial_monitor)
        continue;
      MONITORINFO info{sizeof(info)};
      Require(GetMonitorInfoW(monitor, &info), "fixture target work area unavailable");
      const auto probe = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, info.rcWork.left + 4, info.rcWork.top + 4, 1, 1,
                                         nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
      Require(probe != nullptr, "fixture monitor DPI probe could not be created");
      const auto target_dpi = GetDpiForWindow(probe);
      DestroyWindow(probe);
      if (target_dpi != dpi)
        continue;
      Require(SetWindowPos(window, nullptr, info.rcWork.left + 8, info.rcWork.top + 8, 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE),
              "fixture monitor move failed");
      Require(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) == monitor,
              "fixture did not reach the intended same-DPI monitor");
      FitsCurrentWorkArea(window, {101, 102, 103, 104, 105, 106, 107, 110, 112});
      const auto moved = Bounds(window);
      WINDOWPOS unchanged{window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE};
      SendMessageW(window, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&unchanged));
      Unshifted(window, moved);
      ++checked;
    }
    Require(SetWindowPos(window, nullptr, original.left, original.top, original.right - original.left,
                         original.bottom - original.top, SWP_NOZORDER | SWP_NOACTIVATE),
            "fixture monitor restore failed");
    std::cout << "Picker same-DPI monitor moves checked: " << checked << '\n';
  }
  Unshifted(window, expected);
}
HWND FixtureWindow() {
  for (auto window = GetTopWindow(nullptr); window; window = GetNextWindow(window, GW_HWNDNEXT)) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    wchar_t name[80]{};
    GetClassNameW(window, name, 80);
    if (process == GetCurrentProcessId() && std::wstring_view(name) == L"STFCProfilesLauncherV1")
      return window;
  }
  return nullptr;
}
void Select(HWND window, int index) {
  const auto combo = GetDlgItem(window, 101);
  Require(SendMessageW(combo, CB_SETCURSEL, index, 0) != CB_ERR, "fixture profile row was not selectable");
  SendMessageW(window, WM_COMMAND, MAKEWPARAM(101, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}
std::wstring Row(HWND combo, int index) {
  const auto length = SendMessageW(combo, CB_GETLBTEXTLEN, index, 0);
  Require(length != CB_ERR, "fixture could not inspect a profile label");
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  Require(SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(text.data())) != CB_ERR,
          "fixture could not read a profile label");
  text.resize(static_cast<std::size_t>(length));
  return text;
}
void QuietOrdinaryChanges(HWND window, const Geometry& geometry) {
  const auto defaults_before = default_requests.load(), launches_before = launches.load();
  const auto combo = GetDlgItem(window, 101), edit = GetDlgItem(window, 102), play = GetDlgItem(window, 103);
  Select(window, 0);
  SetWindowTextW(edit, L"Unfinished ordinary label");
  SendMessageW(edit, EM_SETSEL, 2, 7);
  Focus(edit);
  for (int activity : {1, 2, 0}) {
    ordinary_activity = activity;
    Wait([&] {
      const auto label = Row(combo, 0);
      return activity == 1 ? !IsWindowEnabled(play) && label == L"Default (existing setup) (running)"
           : activity == 2 ? !IsWindowEnabled(play) && label == L"Default (existing setup) (needs attention)"
                           : IsWindowEnabled(play) && label == L"Default (existing setup)";
    }, "ordinary external activity did not reconcile automatically");
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    Require(Text(edit) == L"Unfinished ordinary label" && start == 2 && end == 7 && Focused() == edit &&
                SendMessageW(combo, CB_GETCURSEL, 0, 0) == 0,
            "ordinary observation changed selection, draft or focus");
    if (activity == 1)
      Require(Text(GetDlgItem(window, 107)) == L"Your ordinary game is already running.",
              "Default kind hid the observed running status");
    Unshifted(window, geometry);
  }
  Require(default_requests == defaults_before && launches == launches_before,
          "ordinary observation wrote Default or launched a game");
  std::cout << "Ordinary activity: external start/exit, unavailable, fixed geometry and preserved draft/focus passed\n";
}
void QuietSessionChanges(HWND window, const Geometry& geometry) {
  const auto defaults_before = default_requests.load();
  const auto combo = GetDlgItem(window, 101), edit = GetDlgItem(window, 102), play = GetDlgItem(window, 103),
             refresh = GetDlgItem(window, 106);
  Select(window, 2);
  Require(!IsWindowEnabled(play), "fixture running row was not initially blocked");
  SetWindowTextW(edit, L"My unsaved profile name");
  SendMessageW(edit, EM_SETSEL, 3, 8);
  Focus(edit);
  const auto unchanged = quiet_requests.load();
  SendMessageW(combo, CB_SETITEMDATA, 2, 0x57F);
  Wait([&] { return quiet_requests >= unchanged + 2; }, "idle session observation did not run automatically");
  Require(SendMessageW(combo, CB_GETITEMDATA, 2, 0) == 0x57F,
          "unchanged background observations replaced native combo rows");
  int check = 0;
  const auto draft_stayed = [&] {
    ++check;
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    Require(Text(edit) == L"My unsaved profile name" && start == 3 && end == 8,
            "background observation replaced a draft name or its edit selection");
    Require(SendMessageW(combo, CB_GETCURSEL, 0, 0) == 2 && IsWindowEnabled(refresh) && IsWindowEnabled(edit) &&
                IsWindowEnabled(combo),
            "background observation moved selection or disabled interactive controls");
    try {
      Unshifted(window, geometry);
    } catch (...) {
      std::cerr << "Automatic observation geometry check " << check << '\n';
      throw;
    }
  };
  draft_stayed();
  Require(Focused() == edit, "idle observation stole draft edit focus");
  externally_running = false;
  Wait([&] { return IsWindowEnabled(play) && Row(combo, 2) == L"Already running"; },
       "externally closed session stayed running without a manual Refresh");
  Require(Text(GetDlgItem(window, 107)).find(L"already running") == std::wstring::npos,
          "external closure left a stale selected-session status");
  draft_stayed();
  Require(Focused() == edit, "session activity refresh stole draft edit focus");
  externally_running = true;
  reply_mode = 3;
  Wait([&] { return SendMessageW(combo, CB_GETCOUNT, 0, 0) == 33 && !IsWindowEnabled(play); });
  Focus(combo);
  SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
  Require(SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0), "fixture dropdown did not open");
  SendMessageW(combo, CB_SETTOPINDEX, 12, 0);
  const auto top = SendMessageW(combo, CB_GETTOPINDEX, 0, 0);
  Require(top == 12, "fixture dropdown did not expose its scrolled rows");
  const auto open_requests = quiet_requests.load();
  externally_running = false;
  Wait([&] { return quiet_requests >= open_requests + 2; });
  Require(SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) && Row(combo, 2) == L"Already running (running)" &&
              SendMessageW(combo, CB_GETTOPINDEX, 0, 0) == top,
          "session observation interrupted an open, scrolled dropdown");
  draft_stayed();
  Require(Focused() == combo, "background observation stole dropdown focus");
  SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
  Wait([&] { return IsWindowEnabled(play) && Row(combo, 2) == L"Already running"; },
       "closed dropdown did not reconcile an externally stopped session");
  draft_stayed();
  reply_mode = 0;
  Wait([&] { return SendMessageW(combo, CB_GETCOUNT, 0, 0) == 3; });
  draft_stayed();
  Require(default_requests == defaults_before, "idle session observation requested a Default catalog write");
  Select(window, 1);
  std::cout << "Picker automatic observation passed: external closure, idle stability, draft/focus and open dropdown\n";
}
Json Entry(const char* id, std::string name, const char* kind, const char* activity) {
  return {{"id", id}, {"name", std::move(name)}, {"kind", kind}, {"activity", activity},
          {"state", "active"}, {"revision", "fixture"}};
}
Json ManagedEntry() {
  auto entry = Entry(managed_id, "Science & 星", "isolated", "stopped");
  const bool archived = managed == Managed::Archived;
  entry["state"] = archived ? "archived" : "active";
  entry["revision"] = archived ? "archived-revision" : "active-revision";
  entry["directory"] = archived ? "C:/fixture/archives/星" : "C:/fixture/profiles/星";
  return entry;
}
void FolderSink(const std::filesystem::path& directory) {
  Require(GetCurrentThreadId() != ui_thread.load(), "Explorer dispatch blocked the UI thread");
  const auto expected = opened == 0 ? L"C:/fixture" : opened == 1 ? L"C:/fixture/profiles/星" : L"C:/fixture/archives/星";
  Require(directory == expected, "folder action did not follow the catalog response");
  if (fail_folder.exchange(false))
    throw std::runtime_error("Fixture Explorer failure.");
  ++opened;
}
struct Admission final : stfc::profiles::LauncherAdmission {};
void PickerFooterContract(const stfc::profiles::windows_ui::PickerLayout& layout) {
  const auto path = layout.installation;
  Require(path.x == 24 && path.y == layout.height - 24 && path.width == layout.width - 48 && path.height == 16,
          "picker layout does not use the shared bottom installation slot");
  Require(path.y >= layout.footer && layout.primary.y + layout.primary.height <= path.y &&
              layout.refresh.y + layout.refresh.height <= path.y,
          "picker actions or header path invade the installation footer");
  const auto bounded = [&](stfc::profiles::windows_ui::Box box) {
    Require(box.x >= 0 && box.y >= 0 && box.width > 0 && box.height > 0 && box.x + box.width <= layout.width &&
                box.y + box.height <= layout.height,
            "picker boundary layout clips a control");
  };
  for (const auto box :
       {layout.profile_label, layout.name_label, layout.name, layout.create, layout.rename, layout.status_label,
        layout.status, layout.progress, layout.refresh, layout.primary, path, layout.name_field, layout.active,
        layout.archived, layout.folder, layout.repair, layout.archive, layout.restore, layout.archive_hint, layout.erase})
    bounded(box);
  const auto left_of = [](auto a, auto b) { return a.x + a.width < b.x; };
  Require(left_of(layout.active, layout.archived) && left_of(layout.combo, layout.folder) &&
              left_of(layout.archive_hint, layout.erase) && left_of(layout.refresh, layout.repair) &&
              left_of(layout.repair, layout.archive) && left_of(layout.archive, layout.primary) &&
              left_of(layout.repair, layout.restore) && layout.restore.y + layout.restore.height <= path.y &&
              layout.folder.y + layout.folder.height <= layout.erase.y,
          "profile management controls overlap");
  for (const auto box : layout.cards)
    bounded(box);
  auto closed_combo = layout.combo;
  closed_combo.height = 36;
  bounded(closed_combo);
  if (layout.dense)
    Require(layout.name_label.x + layout.name_label.width <= layout.name_field.x,
            "dense picker name label overlaps its adjacent field");
}
void PickerWorkAreaMatrix() {
  using namespace stfc::profiles::windows_ui;
  constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  for (const auto work : {SIZE{1366, 768}, SIZE{1920, 1080}}) {
    for (const auto percent : {125, 150, 175, 200}) {
      const auto dpi = static_cast<UINT>(96 * percent / 100);
      RECT frame{};
      Require(AdjustWindowRectExForDpi(&frame, style, FALSE, WS_EX_APPWINDOW, dpi),
              "virtual picker frame metrics unavailable");
      const auto frame_width = frame.right - frame.left, frame_height = frame.bottom - frame.top;
      const auto work_height = work.cy - MulDiv(48, dpi, 96);
      const auto available =
          AvailableForWorkArea({20, 30, 20 + work.cx, 30 + work_height}, dpi, frame_width, frame_height);
      const PickerLayout layout(available);
      PickerFooterContract(layout);
      Require(layout.width <= available.width && layout.height <= available.height,
              "chosen picker client exceeds the available work area");
      const auto client_width = std::min(MulDiv(layout.width, dpi, 96), static_cast<int>(work.cx - frame_width));
      const auto client_height = std::min(MulDiv(layout.height, dpi, 96), static_cast<int>(work_height - frame_height));
      const auto visible = [&](Box box) {
        Require(box.x >= 0 && box.y >= 0 && box.width > 0 && box.height > 0,
                "picker fitted layout produced a missing or inverted control");
        Require(MulDiv(box.x, dpi, 96) + MulDiv(box.width, dpi, 96) <= client_width &&
                    MulDiv(box.y, dpi, 96) + MulDiv(box.height, dpi, 96) <= client_height,
                "picker fitted layout clips a control at the selected scale");
      };
      for (const auto box :
           {layout.profile_label, layout.name_label, layout.name, layout.create, layout.rename, layout.status_label,
            layout.status, layout.progress, layout.refresh, layout.primary, layout.installation, layout.name_field,
            layout.active, layout.archived, layout.folder, layout.repair, layout.archive, layout.restore, layout.erase})
        visible(box);
      for (const auto box : layout.cards)
        visible(box);
      // The combo's requested height includes its transient drop-down; only its
      // fixed closed selection surface belongs to the permanent form geometry.
      auto closed_combo = layout.combo;
      closed_combo.height = 36;
      visible(closed_combo);
      Require(layout.refresh.x + layout.refresh.width <= layout.primary.x, "picker fitted footer actions overlap");
      Require(layout.status.y + layout.status.height <= layout.progress.y &&
                  layout.progress.y + layout.progress.height <= layout.footer && layout.primary.y >= layout.footer &&
                  layout.refresh.y >= layout.footer,
              "picker fitted status and footer regions overlap");
    }
  }
  PickerFooterContract(PickerLayout(ClientSize{440, 288}));
  PickerFooterContract(PickerLayout(ClientSize{440, 252}, true));
  bool refused = false;
  try {
    (void)PickerLayout(ClientSize{439, 288});
  } catch (const std::exception&) {
    refused = true;
  }
  Require(refused, "unusable picker width produced a clipped window instead of a refusal");
  std::cout << "Picker work-area matrix passed: 1366x768/1920x1080 at125/150/175/200 percent\n";
}
} // namespace

namespace stfc::profiles {
std::string ExecuteCatalogRequest(std::string_view request) {
  struct RequestScope {
    RequestScope() { Require(active_requests.fetch_add(1) == 0, "picker ran overlapping catalog requests"); }
    ~RequestScope() { --active_requests; }
  } request_scope;
  Require(GetCurrentThreadId() != ui_thread.load(), "catalog work ran on the UI thread");
  const auto parsed = Json::parse(request);
  Require(parsed.at("apiVersion") == 2, "picker changed catalog protocol");
  const auto operation = parsed.at("operation").get<std::string>();
  ++requests;
  if (operation == "catalog-location")
    return Json{{"ok", true}, {"catalogRoot", "C:/fixture"}}.dump();
  if (operation == "label" || operation == "archive" || operation == "restore" || operation == "delete") {
    Require(managed != Managed::Absent && parsed.at("id") == managed_id &&
                parsed.at("expectedRevision") == ManagedEntry().at("revision"),
            "management lost the selected identity or revision");
    const bool archived = managed == Managed::Archived;
    if (stale_selection.exchange(false))
      return Json{{"ok", false}, {"error", {{"message", "Fixture revision changed. Refresh."}}}}.dump();
    if (operation == "label") {
      Require(parsed.at("archived") == archived, "label refreshed the wrong catalog");
      return Json{{"ok", true}, {"profile", ManagedEntry()}, {"labelWarning", "Fixture label warning."}}.dump();
    }
    if (operation == "delete") {
      Require(archived && parsed.at("archived") == true && parsed.at("permanent") == true,
              "permanent deletion lost its explicit archived scope");
      ++changes;
      managed = Managed::Absent;
      return Json{{"ok", true}, {"id", managed_id}, {"deleted", true}}.dump();
    }
    Require(archived == (operation == "restore") && !parsed.contains("permanent"), "invalid archive transition");
    ++changes;
    managed = archived ? Managed::Active : Managed::Archived;
    return Json{{"ok", true}, {"profile", ManagedEntry()}}.dump();
  }
  if (operation == "inspect-recovery") {
    ++recovery_inspections;
    if (hold_recovery) {
      recovery_waiting = true;
      Wait([] { return allow_recovery.load(); },
           "held recovery inspection was not released");
    }
    Json entry{
        {"scope", "profiles"},
        {"entry", stopped_id},
        {"name", "Retained fixture profile"},
        {"problem",
         "Fixture interrupted metadata: all original bytes are retained."},
        {"actions", Json::array()},
        {"candidates", Json::array()}};
    if (!recovery_diagnostic_only) {
      entry["revision"] = "fixture-recovery-revision";
      entry["actions"].push_back("keep-current");
    }
    return Json{{"ok", true},
                {"entries", Json::array({entry})},
                {"retained", Json::array()}}
        .dump();
  }
  if (operation == "repair-catalog") {
    Require(parsed.at("scope") == "profiles" &&
                parsed.at("entry") == stopped_id &&
                parsed.at("expectedRevision") == "fixture-recovery-revision" &&
                parsed.at("action") == "keep-current" &&
                parsed.at("confirmed") == true,
            "recovery view lost its exact inspected selection or explicit "
            "confirmation");
    {
      std::lock_guard lock(recovery_request_mutex);
      recovery_request = parsed;
    }
    ++recovery_attempts;
    if (stale_recovery)
      return Json{
          {"ok", false},
          {"error",
           {{"message",
             "Fixture selection changed; inspect again before repair."}}}}
          .dump();
    ++recovery_applied;
    return Json{{"ok", true}, {"changed", true}}.dump();
  }
  if (operation == "launcher-launch") {
    Require(parsed.at("id") == stopped_id && parsed.at("gameDirectory") == expected_game,
            "picker did not retain the explicit selected profile and installation");
    ++launches;
    launched = true;
    return Json{{"ok", true}, {"profile", {{"id", stopped_id}}}, {"processId", 2026}, {"readiness", "ready"}}.dump();
  }
  Require(operation == "launcher-state", "fixture received an unexpected mutation");
  Require(parsed.at("gameDirectory") == expected_game, "profile observation lost its explicit installation");
  if (parsed.value("ensureDefault", false))
    ++default_requests;
  else
    ++quiet_requests;
  if (!inspecting.exchange(true))
    Wait([] { return allow_inspection.load(); });
  if (pause_refresh.exchange(false)) {
    refresh_waiting = true;
    Wait([] { return allow_refresh.load(); });
  }
  if (reply_mode == 1)
    return Json{{"ok", false}, {"error", {{"message", LongError()}}}}.dump();
  Json profiles = Json::array();
  if (parsed.value("archived", false)) {
    Require(!parsed.value("ensureDefault", false), "archived observation tried to create Default");
    ++archived_reads;
    if (managed == Managed::Archived)
      profiles.push_back(ManagedEntry());
  } else if (reply_mode != 2) {
    profiles.push_back(Entry(ordinary_id, "Default", "windows-user",
      ordinary_activity == 1 ? "running" : ordinary_activity == 2 ? "unavailable" : "stopped"));
    profiles.push_back(Entry(stopped_id, LongName(), "isolated", launched ? "running" : "stopped"));
    profiles.push_back(Entry(running_id, "Already running", "isolated", externally_running ? "running" : "stopped"));
    if (managed == Managed::Active)
      profiles.push_back(ManagedEntry());
    if (reply_mode == 3) {
      for (int index = 0; index != 30; ++index) {
        std::array<char, 33> id{};
        std::snprintf(id.data(), id.size(), "%032x", 100 + index);
        profiles.push_back(Entry(id.data(), "Additional profile " + std::to_string(index), "isolated", "stopped"));
      }
    }
  }
  return Json{{"ok", true}, {"profiles", profiles}, {"issues", Json::array()}}.dump();
}
} // namespace stfc::profiles

namespace {
void MaintenancePanelWorkAreaMatrix() {
  using namespace stfc::profiles::windows_ui;
  for (const auto size : {ClientSize{440, 252}, ClientSize{440, 288}, ClientSize{500, 300},
                          ClientSize{560, 379}, ClientSize{560, 380}, ClientSize{620, 530},
                          ClientSize{660, 500}, ClientSize{886, 576}}) {
    const MaintenancePanelLayout layout(size);
    for (const auto dpi : {96, 120, 144, 168, 192}) {
      const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
      const auto visible = [&](Box box) -> RECT {
        const RECT rect{px(box.x), px(box.y), px(box.x) + px(box.width), px(box.y) + px(box.height)};
        Require(!IsRectEmpty(&rect) && rect.left >= 0 && rect.top >= 0 &&
                    rect.right <= px(size.width) && rect.bottom <= px(size.height),
                "maintenance layout clips or inverts a control");
        return rect;
      };
      const auto page = [&](const auto& boxes) {
        for (auto first = boxes.begin(); first != boxes.end(); ++first) {
          const auto a = visible(*first);
          for (auto second = first + 1; second != boxes.end(); ++second) {
            const auto b = visible(*second);
            RECT overlap{};
            Require(!IntersectRect(&overlap, &a, &b), "maintenance page controls overlap at this DPI");
          }
        }
      };
      auto closed_choice = layout.choices;
      closed_choice.height = layout.dense ? 26 : 36;
      page(std::array{layout.installed, closed_choice, layout.prereleases, layout.refresh, layout.notes,
                      layout.details, layout.hint, layout.status, layout.progress, layout.restore,
                      layout.close, layout.install, layout.installation});
      page(std::array{layout.reader_title, layout.reader, layout.back, layout.installation});
      visible(layout.reader_card);
      visible(layout.picker_card);
    }
    Require(layout.reader.height >= 100 && layout.status.height >= 16,
            "maintenance reader or status lost its usable text area");
  }
  std::cout << "Maintenance work-area matrix passed: 440x252 through 886x576 at 100/125/150/175/200 percent\n";
}
HWND NamedFixtureWindow(const wchar_t* kind, const wchar_t* title = nullptr) {
  struct Search { const wchar_t* kind; const wchar_t* title; HWND found = nullptr; } search{kind, title};
  EnumWindows([](HWND window, LPARAM value) -> BOOL {
    auto& search = *reinterpret_cast<Search*>(value);
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    wchar_t name[128]{};
    GetClassNameW(window, name, 128);
    if (process == GetCurrentProcessId() && std::wstring_view(name) == search.kind &&
        (!search.title || Text(window) == search.title)) {
      search.found = window;
      return FALSE;
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&search));
  return search.found;
}
HWND EmbeddedPanel(HWND parent) {
  HWND found = nullptr;
  EnumChildWindows(parent, [](HWND window, LPARAM value) -> BOOL {
    wchar_t name[128]{};
    GetClassNameW(window, name, 128);
    if (std::wstring_view(name) == L"STFCProfilesMaintenancePanelChildV1") {
      *reinterpret_cast<HWND*>(value) = window;
      return FALSE;
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&found));
  return found;
}
void Flushed(HWND window) {
  DWORD_PTR ignored = 0;
  Require(SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &ignored) != 0,
          "maintenance fixture UI stopped responding");
}
void PanelUnshifted(HWND window, const Geometry& expected) {
  const auto current = Bounds(window);
  Require(Equal(current.outer, expected.outer) && Equal(current.client, expected.client) &&
              current.controls.size() == expected.controls.size(), "maintenance state changed its fixed geometry");
  for (const auto& [control, bounds] : expected.controls) {
    const auto found = current.controls.find(control);
    Require(found != current.controls.end() && Equal(bounds, found->second),
            "maintenance state moved or recreated a control");
  }
}
void PanelReady(HWND panel) {
  Wait([&] { return IsWindowEnabled(GetDlgItem(panel, 506)); }, "maintenance inspection did not finish");
  Flushed(panel);
}
void Confirmation(const wchar_t* title, bool accept) {
  HWND dialog = nullptr;
  Wait([&] { dialog = NamedFixtureWindow(L"#32770", title); return dialog != nullptr; },
       "maintenance action skipped its native confirmation");
  Require(GetDlgItem(dialog, IDCANCEL) != nullptr, "maintenance confirmation cannot be cancelled");
  Require(LOWORD(SendMessageW(dialog, DM_GETDEFID, 0, 0)) == IDCANCEL,
          "maintenance confirmation makes the destructive operation the default Enter action");
  PostMessageW(dialog, WM_COMMAND, accept ? IDOK : IDCANCEL, 0);
  Wait([&] { return !IsWindow(dialog); }, "maintenance confirmation did not close");
}
struct DisposableGame {
  std::filesystem::path path;
  DisposableGame() {
    static std::atomic_uint next = 0;
    wchar_t temp[MAX_PATH + 1]{};
    Require(GetTempPathW(MAX_PATH, temp) != 0, "temporary fixture directory unavailable");
    path = std::filesystem::path(temp) / (L"stfc-profiles-panel-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                         std::to_wstring(next.fetch_add(1)));
    Require(std::filesystem::create_directory(path), "disposable fixture directory already exists");
  }
  ~DisposableGame() { std::error_code ignored; std::filesystem::remove(path, ignored); }
};
struct ProducerFixture {
  std::atomic_int inspections = 0, installations = 0, restorations = 0, active = 0;
  std::atomic_int secondary_calls = 0;
  std::atomic_bool offline = false, fail = false, held = false, release = false, cancelled = false;
  std::atomic_bool hold_inspection = false, inspection_waiting = false, release_inspection = false;
  std::atomic_bool observed_prereleases = false;
  bool secondary_available = false, recommended = true, secondary_confirmation = true, fail_install = false;
  std::atomic_bool needs_reopen = false;
  std::string installed_key;
  struct Call {
    ProducerFixture& owner;
    explicit Call(ProducerFixture& owner) : owner(owner) {
      Require(GetCurrentThreadId() != ui_thread.load(), "maintenance producer ran on the UI thread");
      Require(owner.active.fetch_add(1) == 0, "maintenance producers overlapped");
    }
    ~Call() { --owner.active; }
  };
  stfc::profiles::WindowsMaintenancePanelOptions Options(bool prereleases = false) {
    using namespace stfc::profiles;
    WindowsMaintenancePanelOptions options;
    options.title = L"Disposable mod maintenance";
    options.heading = L"Update & repair fixture";
    options.supports_prerelease_filter = prereleases;
    options.inspect = [this](const WindowsMaintenancePanelRequest& request, const std::function<bool()>&) {
      Call call(*this);
      observed_prereleases = request.include_prereleases;
      ++inspections;
      if (hold_inspection) {
        inspection_waiting = true;
        Wait([&] { return release_inspection.load(); }, "held inspection was not safely released");
        inspection_waiting = false;
      }
      if (fail)
        throw std::runtime_error(LongError() + LongError() + "End of inspection failure");
      WindowsMaintenancePanelSnapshot snapshot;
      snapshot.installed = "Installed fixture payload";
      snapshot.summary = offline ? "Offline. Refresh to retry." : "Choose a version to install.";
      snapshot.warning = offline;
      snapshot.details = offline ? "Release discovery unavailable; installed state and backup remain available."
                                 : "Verified fixture inspection";
      snapshot.backup_key = "opaque-backup";
      snapshot.backup_confirmation = "Restore the disposable fixture backup?";
      if (secondary_available) {
        snapshot.secondary_action_label = needs_reopen ? "Reopen games" : "Fix shortcuts";
        snapshot.secondary_action_key = needs_reopen ? "reopen-key" : "shortcuts-key";
        if (secondary_confirmation && !needs_reopen)
          snapshot.secondary_action_confirmation = "Repair the fixture shortcuts?";
      }
      if (!offline) {
        snapshot.choices.push_back({"recent-key", "Recent fixture",
                                    "Recent release notes\r\n" + LongError() + LongError() + "End of recent notes",
                                    "Install recent", "Install the recent fixture?", false});
        snapshot.choices.push_back({"recommended-key", "Recommended fixture", "Recommended release notes",
                                    "Install recommended", "Install the recommended fixture?", recommended});
        if (request.include_prereleases)
          snapshot.choices.push_back({"prerelease-key", "Prerelease fixture", "Prerelease release notes",
                                      "Install prerelease", "Install the prerelease fixture?", false, true,
                                      "Check prerelease compatibility.\r\nUse only with a supported launcher."});
        if (secondary_available) {
          snapshot.choices.push_back({"missing-key", "Version without notes", "", "Install version",
                                      "Install this version?"});
          snapshot.choices.push_back({"backup-key", "Local backup", "Backup metadata", "Restore selected",
                                      "Restore the selected backup?", false, false, "Local backup only."});
        }
      }
      return snapshot;
    };
    options.install = [this](const WindowsMaintenancePanelChoice& choice, const std::function<bool()>& cancel) {
      Call call(*this);
      installed_key = choice.key;
      ++installations;
      if (fail_install) {
        needs_reopen = true;
        throw std::runtime_error("Fixture install completed; some games need reopening.");
      }
      if (held) {
        Wait([&] { if (cancel()) cancelled = true; return release.load(); },
             "held maintenance producer was not safely released");
      }
      return std::string("Fixture installation completed");
    };
    options.restore = [this](std::string_view key) {
      Call call(*this);
      Require(key == "opaque-backup", "restore lost the opaque producer backup key");
      ++restorations;
      return std::string("Fixture backup restored");
    };
    if (secondary_available)
      options.secondary_action = [this](std::string_view key, const std::function<bool()>&) {
        Call call(*this);
        Require(key == (needs_reopen ? "reopen-key" : "shortcuts-key"), "secondary action lost its opaque key");
        ++secondary_calls;
        return std::string("Fixture secondary action completed");
      };
    return options;
  }
};
void PanelSelect(HWND panel, int index) {
  SendDlgItemMessageW(panel, 503, CB_SETCURSEL, index, 0);
  SendMessageW(panel, WM_COMMAND, MAKEWPARAM(503, CBN_SELCHANGE), reinterpret_cast<LPARAM>(GetDlgItem(panel, 503)));
}
void CloseFixture(HWND window, ProducerFixture& producer) {
  producer.release = true;
  producer.release_inspection = true;
  for (const auto* title : {L"Confirm installation", L"Restore backup", L"Confirm action"})
    if (const auto dialog = NamedFixtureWindow(L"#32770", title))
      PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
  if (window && IsWindow(window))
    PostMessageW(window, WM_CLOSE, 0, 0);
}
void CheckPanelReader(HWND window, HWND panel, ProducerFixture& producer, const Geometry& geometry, int trigger,
                      std::initializer_list<std::wstring_view> expected, bool scroll = false) {
  const auto opener = GetDlgItem(panel, trigger), reader = GetDlgItem(panel, 514), back = GetDlgItem(panel, 515);
  const auto calls = [&] {
    return std::array{producer.inspections.load(), producer.installations.load(), producer.restorations.load(),
                      producer.secondary_calls.load(), admissions.load(), launches.load()};
  };
  const auto before = calls();
  const auto index = SendDlgItemMessageW(panel, 503, CB_GETCURSEL, 0, 0);
  const auto label = Text(GetDlgItem(panel, 503)), status = Text(GetDlgItem(panel, 505));
  Require(IsWindowVisible(opener) && IsWindowEnabled(opener), "maintenance reader is unavailable");
  Focus(opener);
  PostMessageW(opener, WM_KEYDOWN, VK_RETURN, 0);
  Wait([&] { return IsWindowVisible(reader) && Focused() == reader; }, "reader did not take keyboard focus");
  if (window != panel)
    Wait([&] { return !IsWindowEnabled(GetDlgItem(window, 113)) && !IsWindowEnabled(GetDlgItem(window, 114)); },
         "reading left launcher navigation active");
  Flushed(panel);
  const auto title = Text(GetDlgItem(panel, 513)), text = Text(reader);
  Require(IsWindowVisible(GetDlgItem(panel, 513)) && IsWindowVisible(back) && Text(back) == L"Back to Mod" &&
              (trigger == 504 ? title.starts_with(L"Release notes") && !label.empty() && title.ends_with(label)
                              : title == L"Installation details"),
          "maintenance reader lost its context or Back action");
  for (const auto part : expected)
    Require(text.find(part) != std::wstring::npos, "reader omitted selected notes or full installation diagnostics");
  for (const int id : {502, 503, 504, 505, 506, 507, 508, 509, 510, 511, 512, 516})
    Require(!IsWindowVisible(GetDlgItem(panel, id)), "reader left a main-page control visible");
  FitsCurrentWorkArea(panel, {501, 513, 514, 515});
  PanelUnshifted(window, geometry);
  const auto style = GetWindowLongPtrW(reader, GWL_STYLE);
  Require((style & ES_MULTILINE) && (style & ES_READONLY) && (style & WS_TABSTOP) &&
              SendMessageW(reader, EM_GETFIRSTVISIBLELINE, 0, 0) == 0,
          "reader does not start at the top of a read-only scrollable text field");
  if (scroll) {
    Require((style & WS_VSCROLL) != 0, "long reader content has no scrollbar");
    if (trigger == 504)
      Capture(window, L"STFC_UI_FIXTURE_READER_CAPTURE");
    ScrollableDiagnostic(reader);
  }
  SendMessageW(reader, EM_SETSEL, 0, -1);
  DWORD start = 0, end = 0;
  SendMessageW(reader, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  Require(start == 0 && end == text.size(), "reader did not allow selecting the full text for copying");

  // Tab must reach Back after the queued Enter and stale commands have been processed.
  PostMessageW(reader, WM_KEYDOWN, VK_RETURN, 0);
  PostMessageW(GetDlgItem(panel, 507), WM_KEYDOWN, VK_RETURN, 0);
  for (const int id : {507, 509, 506, 508})
    PostMessageW(panel, WM_COMMAND, id, 0);
  if (window != panel) {
    PostMessageW(window, WM_COMMAND, 113, 0);
    PostMessageW(window, WM_COMMAND, 103, 0);
  }
  PostMessageW(reader, WM_KEYDOWN, VK_TAB, 0);
  Wait([&] { return Focused() == back; }, "a hidden action intercepted reader keyboard navigation");
  Require(IsWindowVisible(reader) && calls() == before, "a hidden action ran while reading");
  if (trigger == 504)
    PostMessageW(back, WM_KEYDOWN, VK_RETURN, 0);
  else {
    Focus(reader);
    PostMessageW(reader, WM_KEYDOWN, VK_ESCAPE, 0);
  }
  Wait([&] { return !IsWindowVisible(reader) && Focused() == opener; }, "Back did not restore focus to its opener");
  if (window != panel)
    Wait([&] { return IsWindowEnabled(GetDlgItem(window, 113)) && IsWindowEnabled(GetDlgItem(window, 114)); },
         "Back left launcher navigation locked");
  Flushed(panel);
  Require(!IsWindowVisible(back) && !IsWindowVisible(GetDlgItem(panel, 513)) &&
              SendDlgItemMessageW(panel, 503, CB_GETCURSEL, 0, 0) == index && Text(GetDlgItem(panel, 503)) == label &&
              Text(GetDlgItem(panel, 505)) == status && calls() == before,
          "leaving the reader changed the version, status or producer state");
  PanelUnshifted(window, geometry);
}
void PrereleaseFilter(HWND window, HWND panel, ProducerFixture& producer, const Geometry& geometry) {
  const auto filter = GetDlgItem(panel, 511);
  Require(filter && IsWindowVisible(filter) && IsWindowEnabled(filter) && Text(filter) == L"Include prereleases"
              && SendMessageW(filter, BM_GETCHECK, 0, 0) == BST_UNCHECKED && !producer.observed_prereleases,
          "prerelease filter was unavailable or enabled by default");
  FitsCurrentWorkArea(panel, {502, 503, 504, 505, 506, 507, 508, 509, 511});
  const auto toggle_held = [&](bool include) {
    producer.release_inspection = false;
    producer.hold_inspection = true;
    SendMessageW(filter, BM_CLICK, 0, 0);
    Wait([&] { return producer.inspection_waiting.load(); }, "filter did not start a read-only inspection");
    Require(producer.observed_prereleases == include && !IsWindowEnabled(filter)
                && SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 0
                && !IsWindowEnabled(GetDlgItem(panel, 504)) && !IsWindowEnabled(GetDlgItem(panel, 512))
                && !IsWindowEnabled(GetDlgItem(panel, 507)) && !IsWindowEnabled(GetDlgItem(panel, 509)),
            "filter change retained stale release choices or failed to freeze its inspection request");
    const auto inspections = producer.inspections.load();
    SendMessageW(filter, BM_SETCHECK, include ? BST_UNCHECKED : BST_CHECKED, 0);
    SendMessageW(panel, WM_COMMAND, MAKEWPARAM(511, BN_CLICKED), reinterpret_cast<LPARAM>(filter));
    SendMessageW(panel, WM_COMMAND, 507, 0);
    SendMessageW(panel, WM_COMMAND, 512, 0);
    Require(SendMessageW(filter, BM_GETCHECK, 0, 0) == (include ? BST_CHECKED : BST_UNCHECKED)
                && producer.inspections == inspections && producer.installations == 0 && producer.restorations == 0
                && !IsWindowVisible(GetDlgItem(panel, 514)),
            "busy filter admitted another request, stale install, or changed its visible selection");
    PanelUnshifted(window, geometry);
    producer.hold_inspection = false;
    producer.release_inspection = true;
    PanelReady(panel);
    PanelUnshifted(window, geometry);
  };
  toggle_held(true);
  Require(SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 3,
          "explicit prerelease request did not populate the producer's additional choice");
  PanelSelect(panel, 2);
  Require(Text(GetDlgItem(panel, 516)).starts_with(L"Check prerelease compatibility."), "prerelease warning was hidden");
  CheckPanelReader(window, panel, producer, geometry, 512,
                   {L"Prerelease fixture", L"Check prerelease compatibility.", L"Use only with a supported launcher."});
  CheckPanelReader(window, panel, producer, geometry, 504, {L"Prerelease release notes"});
  Capture(window, L"STFC_UI_FIXTURE_PANEL_CAPTURE");
  toggle_held(false);
  Require(SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 2
              && SendDlgItemMessageW(panel, 503, CB_GETCURSEL, 0, 0) == 1
              && !Text(GetDlgItem(panel, 516)).starts_with(L"Check prerelease compatibility."),
          "turning prereleases off retained the old prerelease selection");
  CheckPanelReader(window, panel, producer, geometry, 504, {L"Recommended release notes"});
  producer.fail = true;
  SendMessageW(filter, BM_CLICK, 0, 0);
  PanelReady(panel);
  Require(SendMessageW(filter, BM_GETCHECK, 0, 0) == BST_CHECKED && producer.observed_prereleases
              && SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 0
              && !IsWindowEnabled(GetDlgItem(panel, 504))
              && !IsWindowEnabled(GetDlgItem(panel, 507)) && !IsWindowEnabled(GetDlgItem(panel, 509)),
          "failed filtered inspection restored stale release or backup choices");
  PanelUnshifted(window, geometry);
  producer.fail = false;
  SendMessageW(filter, BM_CLICK, 0, 0);
  PanelReady(panel);
  SendMessageW(filter, BM_CLICK, 0, 0);
  PanelReady(panel);
  PanelSelect(panel, 2);
  Require(producer.installations == 0 && producer.restorations == 0,
          "changing the prerelease filter executed a maintenance operation");
  PostMessageW(panel, WM_COMMAND, 507, 0);
  Confirmation(L"Confirm installation", false);
  Require(producer.installations == 0, "declining prerelease confirmation installed a choice");
  PostMessageW(panel, WM_COMMAND, 507, 0);
  Confirmation(L"Confirm installation", true);
  Wait([&] { return producer.installations == 1; });
  PanelReady(panel);
  Require(producer.installed_key == "prerelease-key" && producer.observed_prereleases
              && SendMessageW(filter, BM_GETCHECK, 0, 0) == BST_CHECKED,
          "explicit prerelease install or follow-up inspection lost the selected producer request");
  PanelUnshifted(window, geometry);
}
void PanelCase(std::string_view mode) {
  using namespace stfc::profiles;
  DisposableGame game;
  const auto utf8 = game.path.u8string();
  expected_game.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
  allow_inspection = true;
  ui_thread = GetCurrentThreadId();
  ProducerFixture producer;
  producer.offline = mode == "offline";
  producer.held = mode == "busy";
  const bool prereleases = mode == "prereleases" || mode == "prereleases-standalone";
  auto options = producer.Options(prereleases);
  const bool standalone = mode == "standalone" || mode == "prereleases-standalone";
  for (int instance = 0; instance != (mode == "standalone" ? 2 : 1); ++instance) {
    auto controller = std::async(std::launch::async, [&] {
      HWND window = nullptr;
      try {
        Wait([&] {
          window = standalone ? NamedFixtureWindow(L"STFCProfilesMaintenancePanelV1") : FixtureWindow();
          return window && (standalone || (inspecting && IsWindowEnabled(GetDlgItem(window, 106)) &&
                                           SendDlgItemMessageW(window, 101, CB_GETCOUNT, 0, 0) == 3));
        }, "maintenance host did not become ready");
        if (!standalone) {
          Require(GetDlgItem(window, 113) && GetDlgItem(window, 114), "optional maintenance navigation is missing");
          Require(producer.inspections == 0, "opening Profiles unexpectedly ran the maintenance producer");
          if (mode == "controls")
            Require(ShowExistingWindowsMaintenanceView(game.path, "repair"),
                    "external repair reveal could not initialize the never-opened Mod tab");
          else
            SendMessageW(window, WM_COMMAND, 114, 0);
        }
        HWND panel = nullptr;
        Wait([&] {
          panel = standalone ? window : EmbeddedPanel(window);
          return panel && IsWindowVisible(panel) && GetDlgItem(panel, 503);
        }, "maintenance page did not become visible");
        PanelReady(panel);
        if (mode == "controls") {
          const auto inspected = producer.inspections.load();
          ShowWindowsMaintenancePanel(game.path, options);
          Require(producer.inspections == inspected &&
                      !NamedFixtureWindow(L"STFCProfilesMaintenancePanelV1"),
                  "duplicate repair opening created a competing panel or reran a producer");
        }
        const auto geometry = Bounds(window);
        FitsCurrentWorkArea(panel, {501, 502, 503, 504, 505, 506, 507, 508, 509, 512, 516});
        Require(Text(GetDlgItem(panel, 504)) == L"Release notes" &&
                    Text(GetDlgItem(panel, 512)) == L"Installation details" &&
                    !IsWindowVisible(GetDlgItem(panel, 514)) && !IsWindowVisible(GetDlgItem(panel, 515)) &&
                    Text(GetDlgItem(panel, 505)) == (producer.offline ? L"Offline. Refresh to retry."
                                                                     : L"Choose a version to install."),
                "main Mod page did not separate reading actions from the inline summary");
        for (const int id : {504, 505, 512, 516})
          Require(IsWindowVisible(GetDlgItem(panel, id)) &&
                      !(GetWindowLongPtrW(GetDlgItem(panel, id), GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL)),
                  "main Mod page hid a reading action or retained permanent text scrollbars");
        if (prereleases) {
          PrereleaseFilter(window, panel, producer, geometry);
          Require(admissions == 0 && launches == 0, "prerelease inspection launched a profile");
          PostMessageW(window, WM_CLOSE, 0, 0);
          return;
        }
        Require(!IsWindowVisible(GetDlgItem(panel, 511)) && !producer.observed_prereleases,
                "producer without prerelease capability exposed the filter or received an opt-in");
        Require(Text(GetDlgItem(panel, 502)).find(L"Installed fixture payload") != std::wstring::npos,
                "maintenance inspection discarded the installed state");
        if (mode == "controls")
          Capture(window, L"STFC_UI_FIXTURE_PANEL_CAPTURE");
        if (mode == "offline") {
          Require(SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 0 &&
                      !IsWindowEnabled(GetDlgItem(panel, 504)) &&
                      !IsWindowEnabled(GetDlgItem(panel, 507)) && IsWindowEnabled(GetDlgItem(panel, 509)),
                  "offline release discovery removed backup repair or admitted an empty choice");
          CheckPanelReader(window, panel, producer, geometry, 512,
                           {L"Installed fixture payload", L"Release discovery unavailable"});
          PostMessageW(panel, WM_COMMAND, 509, 0);
          Confirmation(L"Restore backup", true);
          Wait([&] { return producer.restorations == 1; });
          PanelReady(panel);
          producer.fail = true;
          PostMessageW(panel, WM_COMMAND, 506, 0);
          Wait([&] { return Text(GetDlgItem(panel, 505)).find(L"Long picker diagnostic") != std::wstring::npos; });
          PanelReady(panel);
          CheckPanelReader(window, panel, producer, geometry, 512,
                           {L"Long picker diagnostic", L"\u661f", L"End of inspection failure"}, true);
          Require(SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 0 &&
                      !IsWindowEnabled(GetDlgItem(panel, 507)) && !IsWindowEnabled(GetDlgItem(panel, 509)),
                  "producer failure advertised stale installation choices or backup authority");
          PanelUnshifted(window, geometry);
          producer.fail = false;
          PostMessageW(panel, WM_COMMAND, 506, 0);
          Wait([&] { return IsWindowEnabled(GetDlgItem(panel, 509)); });
          PanelReady(panel);
          PanelUnshifted(window, geometry);
        } else {
          Require(SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 2 &&
                      SendDlgItemMessageW(panel, 503, CB_GETCURSEL, 0, 0) == 1,
                  "maintenance did not honor the producer-selected choice");
          CheckPanelReader(window, panel, producer, geometry, 504, {L"Recommended release notes"});
          PanelSelect(panel, 0);
          CheckPanelReader(window, panel, producer, geometry, 504,
                           {L"Recent release notes", L"\u661f", L"End of recent notes"}, true);
          CheckPanelReader(window, panel, producer, geometry, 512, {L"Verified fixture inspection"});
          if (!standalone) {
            PostMessageW(window, WM_COMMAND, 103, 0);
            Flushed(window);
            Require(admissions == 0 && launches == 0, "hidden profile Play admitted a launch on the Mod tab");
          }
          if (mode != "busy") {
            Focus(GetDlgItem(panel, 507));
            PostMessageW(GetDlgItem(panel, 507), WM_KEYDOWN, VK_RETURN, 0);
            Confirmation(L"Confirm installation", false);
            Require(producer.installations == instance, "cancelled maintenance confirmation executed its producer");
          }
          PostMessageW(panel, WM_COMMAND, 507, 0);
          Confirmation(L"Confirm installation", true);
          Wait([&] { return producer.installations == instance + 1; });
          Require(producer.installed_key == "recent-key", "installation lost the opaque selected producer choice");
          if (mode == "busy") {
            Wait([&] { return !IsWindowEnabled(GetDlgItem(window, 113)) && !IsWindowEnabled(GetDlgItem(window, 114)); });
            Require(!IsWindowEnabled(GetDlgItem(window, 113)) && !IsWindowEnabled(GetDlgItem(window, 114)),
                    "busy producer left cross-tab navigation enabled");
            Require(!IsWindowEnabled(GetDlgItem(panel, 504)) && !IsWindowEnabled(GetDlgItem(panel, 512)),
                    "busy producer left stale notes or details enabled");
            SendMessageW(panel, WM_COMMAND, 504, 0);
            Require(!IsWindowVisible(GetDlgItem(panel, 514)), "busy operation admitted stale release notes");
            SendMessageW(window, WM_COMMAND, 113, 0);
            PostMessageW(window, WM_COMMAND, 103, 0);
            PostMessageW(GetDlgItem(panel, 507), WM_KEYDOWN, VK_RETURN, 0);
            Flushed(window);
            Require(IsWindowVisible(panel) && admissions == 0 && launches == 0 && producer.installations == 1,
                    "busy maintenance admitted hidden Play, duplicate action, or tab switching");
            PostMessageW(window, WM_CLOSE, 0, 0);
            Wait([&] { return producer.cancelled.load(); }, "closing did not signal the owned producer cancellation");
            Require(IsWindow(window), "maintenance destroyed its parent while the producer still held state");
            producer.release = true;
            Wait([&] { return !IsWindow(window); }, "safe producer completion did not close the requested host");
            return;
          }
          PanelReady(panel);
          Wait([&] { return Text(GetDlgItem(panel, 505)).find(L"Fixture installation completed") != std::wstring::npos; });
          PanelUnshifted(window, geometry);
          if (!standalone) {
            PostMessageW(panel, WM_COMMAND, 509, 0);
            Confirmation(L"Restore backup", false);
            Require(producer.restorations == 0, "cancelled backup confirmation executed restore");
            PostMessageW(panel, WM_COMMAND, 509, 0);
            Confirmation(L"Restore backup", true);
            Wait([&] { return producer.restorations == 1; });
            PanelReady(panel);
            SendMessageW(window, WM_COMMAND, 113, 0);
            Require(!IsWindowVisible(panel), "Profiles navigation did not hide the Mod page");
            Require(ShowExistingWindowsMaintenanceView(game.path, "repair"), "repair reveal did not acknowledge Profiles");
            Require(IsWindowVisible(panel), "external repair reveal did not select the embedded Mod page");
            PanelUnshifted(window, geometry);
          }
        }
        Require(admissions == 0 && launches == 0, "maintenance observation or confirmation launched a profile");
        PostMessageW(window, WM_CLOSE, 0, 0);
      } catch (...) {
        CloseFixture(window, producer);
        throw;
      }
    });
    if (standalone)
      ShowWindowsMaintenancePanel(game.path, options);
    else
      ShowWindowsLauncher(game.path, [] {
        ++admissions;
        return std::make_unique<Admission>();
      }, {}, &options);
    controller.get();
    Require(producer.active == 0, "maintenance returned while its producer still owned callback state");
    Require(!ShowExistingWindowsMaintenanceView(game.path, "repair"), "closed maintenance left a stale reveal endpoint");
  }
  std::cout << "Native maintenance case passed: " << mode << '\n';
}
HWND RecoveryDialog(const wchar_t *title) {
  HWND dialog = nullptr;
  Wait(
      [&] {
        dialog = NamedFixtureWindow(L"#32770", title);
        return dialog != nullptr;
      },
      "native profile recovery dialog did not open");
  return dialog;
}
void ChooseRecovery(HWND dialog, int row = 0) {
  const auto choices = GetDlgItem(dialog, 1101);
  Require(choices && SendMessageW(choices, CB_SETCURSEL, row, 0) != CB_ERR,
          "native recovery choice was not selectable");
  SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(1101, CBN_SELCHANGE),
               reinterpret_cast<LPARAM>(choices));
  PostMessageW(dialog, WM_COMMAND, IDOK, 0);
}
bool RecoveryTextContains(HWND dialog, std::wstring_view text) {
  struct Search {
    std::wstring_view text;
    bool found = false;
  } search{text};
  EnumChildWindows(
      dialog,
      [](HWND child, LPARAM value) -> BOOL {
        auto &search = *reinterpret_cast<Search *>(value);
        if (Text(child).find(search.text) != std::wstring::npos) {
          search.found = true;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.found;
}
HWND RecoveryAcknowledgement(HWND dialog) {
  HWND result = nullptr;
  EnumChildWindows(dialog, [](HWND child, LPARAM value) -> BOOL {
    wchar_t kind[32]{};
    GetClassNameW(child, kind, 32);
    if (std::wstring_view(kind) == L"Button" && Text(child) == L"OK") {
      *reinterpret_cast<HWND*>(value) = child;
      return FALSE;
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&result));
  return result;
}
void CloseRecoveryDialogs() {
  // Only this fixture's windows. A held progress action must finish before its
  // dialog closes, so release the fake sink before unwinding the modal chain.
  allow_recovery = true;
  for (int attempt = 0; attempt != 100; ++attempt) {
    bool any = false;
    EnumWindows(
        [](HWND window, LPARAM value) -> BOOL {
          DWORD process = 0;
          GetWindowThreadProcessId(window, &process);
          wchar_t kind[32]{};
          GetClassNameW(window, kind, 32);
          if (process != GetCurrentProcessId() ||
              std::wstring_view(kind) != L"#32770")
            return TRUE;
          *reinterpret_cast<bool *>(value) = true;
          if (GetDlgItem(window, IDNO))
            PostMessageW(window, WM_COMMAND, IDNO, 0);
          else if (GetDlgItem(window, IDCANCEL))
            PostMessageW(window, WM_COMMAND, IDCANCEL, 0);
          else if (GetDlgItem(window, IDOK))
            PostMessageW(window, WM_COMMAND, IDOK, 0);
          else
            PostMessageW(window, WM_CLOSE, 0, 0);
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&any));
    if (!any)
      return;
    std::this_thread::sleep_for(20ms);
  }
}
void PickerRepaints(HWND window, const Geometry& geometry) {
  const auto combo = GetDlgItem(window, 101), status = GetDlgItem(window, 107);
  const auto original = Text(status);
  const auto short_text = [&] {
    Require(!(GetWindowLongPtrW(status, GWL_STYLE) & WS_VSCROLL),
            "short session details kept a native scrollbar");
  };
  short_text();
  RECT short_area{};
  SendMessageW(status, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&short_area));
  SetWindowTextW(status, std::wstring(800, L'W').c_str());
  Require((GetWindowLongPtrW(status, GWL_STYLE) & WS_VSCROLL) != 0, "wrapped text lost its scrollbar");
  RECT long_area{};
  SendMessageW(status, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&long_area));
  Require(short_area.right == long_area.right, "overflow shifted the session text margin");
  ScrollableDiagnostic(status);
  SetWindowTextW(status, original.c_str());
  short_text();
  Focus(combo);
  SendMessageW(window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS), 0);
  SendMessageW(combo, CB_SHOWDROPDOWN, TRUE, 0);
  SendMessageW(combo, CB_SHOWDROPDOWN, FALSE, 0);
  Flushed(window);
  Require(Focused() == combo && !SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0),
          "picker lost focus after the dropdown closed");
  // Windows may send an incremental edit-item draw with a rectangle wider
  // than the label. Only the full face renderer may paint over the chevron.
  const auto dc = CreateCompatibleDC(nullptr);
  const auto bitmap = CreateBitmap(240, 32, 1, 1, nullptr);
  const auto old = SelectObject(dc, bitmap);
  PatBlt(dc, 0, 0, 240, 32, WHITENESS);
  DRAWITEMSTRUCT item{ODT_COMBOBOX, 101, 0, ODA_FOCUS, ODS_COMBOBOXEDIT | ODS_FOCUS, combo, dc, {0, 0, 240, 32}};
  const auto handled = SendMessageW(window, WM_DRAWITEM, 101, reinterpret_cast<LPARAM>(&item));
  const auto untouched = GetPixel(dc, 230, 16) == RGB(255, 255, 255);
  SelectObject(dc, old);
  DeleteObject(bitmap);
  DeleteDC(dc);
  Require(handled && untouched, "native edit repaint overwrote the picker chevron");
  Capture(window, L"STFC_UI_FIXTURE_FOCUS_CAPTURE");
  short_text();
  Unshifted(window, geometry);
  std::cout << "Picker dropdown focus, incremental drawing and short/long session scrollbars passed\n";
}
void ProfileManagement(HWND window, const Geometry& geometry) {
  const auto combo = GetDlgItem(window, 101), edit = GetDlgItem(window, 102), play = GetDlgItem(window, 103),
             refresh = GetDlgItem(window, 106), status = GetDlgItem(window, 107), active = GetDlgItem(window, 116),
             archived = GetDlgItem(window, 117), folder = GetDlgItem(window, 118), archive = GetDlgItem(window, 119),
             restore = GetDlgItem(window, 120), erase = GetDlgItem(window, 121);
  const auto click = [](HWND control) {
    Require(IsWindowEnabled(control) && IsWindowVisible(control), "management action unavailable");
    SendMessageW(control, BM_CLICK, 0, 0);
  };
  const auto ready = [&] {
    Wait([&] { return IsWindowEnabled(refresh) && IsWindowEnabled(window); });
    Flushed(window);
    Unshifted(window, geometry);
  };
  const auto confirm = [&](HWND button, const wchar_t* title) {
    Require(IsWindowVisible(button) && IsWindowEnabled(button), "confirmation action unavailable");
    PostMessageW(button, BM_CLICK, 0, 0);
    const auto dialog = RecoveryDialog(title);
    Flushed(dialog);
    Require(LOWORD(SendMessageW(dialog, DM_GETDEFID, 0, 0)) == IDCANCEL &&
                RecoveryTextContains(dialog, L"Science & 星") &&
                RecoveryTextContains(dialog, L"44444444444444444444444444444444"),
            "confirmation lost the profile identity or safe Enter default");
    return dialog;
  };
  const auto finish = [&](HWND dialog, int action) {
    PostMessageW(dialog, WM_COMMAND, action, 0);
    Wait([&] { return !IsWindow(dialog); });
    Flushed(window);
    ready();
  };
  Require(!IsWindowEnabled(archive) && !IsWindowEnabled(GetDlgItem(window, 105)) && !IsWindowVisible(erase),
          "ordinary setup exposed profile mutations");
  click(folder);
  ready();
  Require(opened == 1, "ordinary setup did not open the Profiles root");
  Select(window, 2);
  Require(!IsWindowEnabled(archive), "running profile allowed archiving");
  click(archived);
  ready();
  Require(!IsWindowVisible(play) && !IsWindowVisible(edit) && !IsWindowEnabled(erase) &&
              !IsWindowEnabled(restore) && Text(status).find(L"No archived") != std::wstring::npos,
          "empty archive retained active actions");
  Capture(window, L"STFC_UI_FIXTURE_EMPTY_ARCHIVE_CAPTURE");
  managed = Managed::Active;
  click(active);
  ready();
  Require(SendMessageW(combo, CB_GETCURSEL, 0, 0) == 2, "returning from Archived lost the active selection");
  Select(window, 3);
  fail_folder = true;
  click(folder);
  ready();
  Require(opened == 1 && Text(status) == L"Fixture label warning.\r\nFixture Explorer failure.",
          "Explorer failure hid the label warning or reported a refresh failure");
  click(refresh);
  ready();
  SetWindowTextW(edit, L"Draft name");
  click(folder);
  ready();
  Require(opened == 2 && Text(edit) == L"Draft name" && Text(status) == L"Fixture label warning.",
          "opening a folder lost the draft name or label warning");
  finish(confirm(archive, L"Archive profile?"), IDCANCEL);
  Require(changes == 0, "cancelling archive changed a profile");
  stale_selection = true;
  finish(confirm(archive, L"Archive profile?"), IDOK);
  Require(changes == 0 && Text(status).find(L"revision changed") != std::wstring::npos &&
              !IsWindowEnabled(archive), "stale archive selection remained actionable");
  click(refresh);
  ready();
  Require(Text(archive).ends_with(L"\u2026") && Text(erase).ends_with(L"\u2026"),
          "profile button ellipses were misdecoded");
  Capture(window, L"STFC_UI_FIXTURE_ACTIVE_CAPTURE");
  PickerRepaints(window, geometry);
  finish(confirm(archive, L"Archive profile?"), IDOK);
  Require(changes == 1 && IsWindowEnabled(restore) && IsWindowEnabled(erase) && !IsWindowVisible(play) &&
              !IsWindowEnabled(play) && !IsWindowEnabled(GetDlgItem(window, 104)) &&
              SendMessageW(combo, CB_GETCURSEL, 0, 0) == 0, "archive did not follow the selected profile");
  const auto reads = archived_reads.load();
  Wait([&] { return archived_reads > reads; }, "archive idle observation read the active catalog");
  SendMessageW(window, WM_COMMAND, 103, 0);
  Require(launches == 0 && admissions == 0, "archived selection launched a game");
  Capture(window, L"STFC_UI_FIXTURE_ARCHIVED_CAPTURE");
  click(folder);
  ready();
  Require(opened == 3, "archived folder did not use the selected archive");
  click(restore);
  ready();
  Require(changes == 2 && IsWindowEnabled(play) && SendMessageW(combo, CB_GETCURSEL, 0, 0) == 3 &&
              Text(edit) == L"Science & 星", "restore lost the active selection");
  finish(confirm(archive, L"Archive profile?"), IDOK);
  click(active);
  ready();
  click(archived);
  ready();
  Require(!IsWindowEnabled(erase) && SendMessageW(combo, CB_GETCURSEL, 0, 0) == CB_ERR,
          "switching to Archived preselected a deletion target");
  Select(window, 0);
  auto dialog = confirm(erase, L"Delete profile permanently?");
  const auto input = GetDlgItem(dialog, 1201);
  Require(input && !IsWindowEnabled(GetDlgItem(dialog, IDOK)), "delete did not require a typed name");
  for (const auto* wrong : {L"science & 星", L"Science & 星 "}) {
    SetWindowTextW(input, wrong);
    SendMessageW(dialog, WM_COMMAND, IDOK, 0);
    Require(IsWindow(dialog) && !IsWindowEnabled(GetDlgItem(dialog, IDOK)) && changes == 3,
            "a mismatched name allowed permanent deletion");
  }
  Capture(dialog, L"STFC_UI_FIXTURE_DELETE_CAPTURE");
  SetWindowTextW(input, L"Science & 星");
  Require(IsWindowEnabled(GetDlgItem(dialog, IDOK)), "exact Unicode name did not enable deletion");
  finish(dialog, IDCANCEL);
  Require(changes == 3, "cancelling deletion changed an archive");
  dialog = confirm(erase, L"Delete profile permanently?");
  SetWindowTextW(GetDlgItem(dialog, 1201), L"Science & 星");
  finish(dialog, IDOK);
  Require(changes == 4 && managed == Managed::Absent && !IsWindowEnabled(erase) && !IsWindowEnabled(restore) &&
              SendMessageW(combo, CB_GETCOUNT, 0, 0) == 0, "delete left a selected archive");
  click(active);
  ready();
  Require(launches == 0 && admissions == 0, "profile management launched a game");
  std::cout << "Profile folders, archive, restore, safe deletion, revision checks and cancellation passed\n";
}
void RecoveryCase(std::string_view mode) {
  DisposableGame game;
  const auto utf8 = game.path.u8string();
  expected_game.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
  ui_thread = GetCurrentThreadId();
  allow_inspection = true;
  recovery_diagnostic_only = mode == "diagnostic";
  hold_recovery = mode == "slow";
  stale_recovery = mode == "stale";
  auto controller = std::async(std::launch::async, [mode] {
    HWND window = nullptr;
    try {
      Wait(
          [&] {
            window = FixtureWindow();
            return window && IsWindowVisible(window) &&
                   IsWindowEnabled(GetDlgItem(window, 106)) &&
                   IsWindowVisible(GetDlgItem(window, 115)) &&
                   IsWindowEnabled(GetDlgItem(window, 115)) &&
                   SendDlgItemMessageW(window, 101, CB_GETCOUNT, 0, 0) == 3;
          },
          "picker Repair entry did not become available");
      const auto geometry = Bounds(window);
      const auto repair = GetDlgItem(window, 115);
      Require(IsWindowVisible(repair) && IsWindowEnabled(repair) &&
                  Text(repair) == L"Find or repair a profile",
              "native Repair entry is missing or inaccessible");
      FitsCurrentWorkArea(window, {103, 106, 112, 115});
      PostMessageW(window, WM_COMMAND, MAKEWPARAM(115, BN_CLICKED),
                   reinterpret_cast<LPARAM>(repair));
      auto menu = RecoveryDialog(L"Repair Profiles");
      Require(
          GetDlgItem(menu, 1101) && GetDlgItem(menu, 1102) &&
              GetDlgItem(menu, IDCANCEL),
          "recovery did not use standard User32 choices and a Close action");
      Require(recovery_inspections == 0 && recovery_attempts == 0 &&
                  recovery_applied == 0,
              "opening the recovery menu changed catalog data");
      if (mode != "cancel") {
        ChooseRecovery(menu);
        if (mode == "slow") {
          Wait([] { return recovery_waiting.load(); },
               "recovery inspection did not reach the held fake sink");
          const auto progress = RecoveryDialog(L"STFC Profiles repair");
          Require(RecoveryTextContains(progress, L"Working"),
                  "slow inspection has no visible progress state");
          Flushed(progress);
          PostMessageW(progress, WM_CLOSE, 0, 0);
          Flushed(progress);
          Require(IsWindow(progress) && recovery_attempts == 0 &&
                      launches == 0 && admissions == 0,
                  "closing slow inspection destroyed owned work or launched a "
                  "game");
          allow_recovery = true;
        }
        const auto entries = RecoveryDialog(L"Inspect profile data");
        Require(
            SendDlgItemMessageW(entries, 1101, CB_GETCOUNT, 0, 0) == 1 &&
                Row(GetDlgItem(entries, 1101), 0)
                        .find(L"Retained fixture profile") !=
                    std::wstring::npos &&
                Text(GetDlgItem(entries, 1102))
                        .find(L"Fixture interrupted metadata") !=
                    std::wstring::npos,
            "diagnostic-only catalog data was hidden from recovery inspection");
        const auto detail_style =
            GetWindowLongPtrW(GetDlgItem(entries, 1102), GWL_STYLE);
        Require((detail_style & ES_READONLY) && (detail_style & ES_MULTILINE) &&
                    (detail_style & WS_VSCROLL),
                "recovery diagnostics cannot be read without editing the data");
        if (mode == "slow") {
          PostMessageW(entries, WM_COMMAND, IDCANCEL, 0);
        } else {
          ChooseRecovery(entries);
          if (mode == "diagnostic") {
            HWND error = nullptr;
            Wait(
                [&] {
                  error =
                      NamedFixtureWindow(L"#32770", L"STFC Profiles repair");
                  return error && RecoveryAcknowledgement(error) &&
                         RecoveryTextContains(error,
                                              L"Fixture interrupted metadata");
                },
                "unrepairable diagnostic entry did not explain its refusal");
            Require(recovery_attempts == 0 && recovery_applied == 0,
                    "diagnostic-only entry reached a mutation boundary");
            PostMessageW(error, WM_COMMAND, GetDlgCtrlID(RecoveryAcknowledgement(error)), 0);
          } else {
            const auto actions = RecoveryDialog(L"Choose a recovery action");
            Require(Row(GetDlgItem(actions, 1101), 0) ==
                        L"Keep current metadata",
                    "validated keep-current action was not available");
            ChooseRecovery(actions);
            const auto confirm =
                RecoveryDialog(L"Confirm STFC Profiles repair");
            Require(GetDlgItem(confirm, IDYES) && GetDlgItem(confirm, IDNO) &&
                        LOWORD(SendMessageW(confirm, DM_GETDEFID, 0, 0)) ==
                            IDNO,
                    "profile repair lacks an explicit Yes/No review with safe "
                    "default");
            Require(recovery_attempts == 0,
                    "profile repair mutated before confirmation");
            PostMessageW(confirm, WM_COMMAND, mode == "keep-no" ? IDNO : IDYES,
                         0);
            if (mode == "stale") {
              HWND error = nullptr;
              Wait(
                  [&] {
                    error =
                        NamedFixtureWindow(L"#32770", L"STFC Profiles repair");
                    return error && RecoveryAcknowledgement(error) &&
                           RecoveryTextContains(error,
                                                L"Fixture selection changed");
                  },
                  "stale recovery revision was not presented as a visible "
                  "refusal");
              Require(
                  recovery_attempts == 1 && recovery_applied == 0,
                  "stale recovery selection was treated as an applied repair");
              PostMessageW(error, WM_COMMAND, GetDlgCtrlID(RecoveryAcknowledgement(error)), 0);
            }
          }
        }
        menu = RecoveryDialog(L"Repair Profiles");
      }
      PostMessageW(menu, WM_COMMAND, IDCANCEL, 0);
      Wait(
          [&] {
            return !NamedFixtureWindow(L"#32770", L"Repair Profiles") &&
                   IsWindowEnabled(window) &&
                   IsWindowEnabled(GetDlgItem(window, 106));
          },
          "closing recovery did not return to the picker");
      const int expected_attempts =
          mode == "keep-yes" || mode == "stale" ? 1 : 0;
      Require(recovery_attempts == expected_attempts &&
                  recovery_applied == (mode == "keep-yes" ? 1 : 0) &&
                  launches == 0 && admissions == 0,
              "recovery cancellation or inspection caused an unconfirmed "
              "mutation or game launch");
      Unshifted(window, geometry);
      PostMessageW(window, WM_CLOSE, 0, 0);
    } catch (...) {
      EnumWindows([](HWND candidate, LPARAM) -> BOOL {
        DWORD process = 0;
        GetWindowThreadProcessId(candidate, &process);
        if (process != GetCurrentProcessId()) return TRUE;
        std::wcerr << L"Recovery fixture window: " << Text(candidate) << L'\n';
        EnumChildWindows(candidate, [](HWND child, LPARAM) -> BOOL {
          if (!Text(child).empty()) std::wcerr << L"  " << GetDlgCtrlID(child) << L": " << Text(child) << L'\n';
          return TRUE;
        }, 0);
        return TRUE;
      }, 0);
      CloseRecoveryDialogs();
      if (window)
        PostMessageW(window, WM_CLOSE, 0, 0);
      throw;
    }
  });
  stfc::profiles::ShowWindowsLauncher(game.path, [] {
    ++admissions;
    throw std::runtime_error(
        "Recovery fixture unexpectedly entered game launch admission.");
    return std::unique_ptr<stfc::profiles::LauncherAdmission>{};
  });
  controller.get();
  std::cout << "Native User32 profile recovery case passed: " << mode << '\n';
}
void SessionRecoveryCase(std::string_view mode) {
  DisposableGame game;
  const auto utf8 = game.path.u8string();
  expected_game.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
  ui_thread = GetCurrentThreadId();
  allow_inspection = true;
  const bool dismiss = mode == "dismiss";
  panel_session_fixture::Reset(dismiss, game.path);
  auto controller = std::async(std::launch::async, [dismiss] {
    HWND window = nullptr;
    try {
      Wait([&] {
        window = FixtureWindow();
        return window && IsWindowVisible(window) && IsWindowEnabled(GetDlgItem(window, 106))
               && IsWindowVisible(GetDlgItem(window, 115)) && IsWindowEnabled(GetDlgItem(window, 115))
               && SendDlgItemMessageW(window, 101, CB_GETCOUNT, 0, 0) == 3;
      }, "session recovery picker did not become ready");
      const auto geometry = Bounds(window);
      PostMessageW(window, WM_COMMAND, MAKEWPARAM(115, BN_CLICKED), reinterpret_cast<LPARAM>(GetDlgItem(window, 115)));
      auto menu = RecoveryDialog(L"Repair Profiles");
      const auto choose_intent = [&](HWND current_menu) {
        ChooseRecovery(current_menu, 4);
        const auto groups = RecoveryDialog(L"Review interrupted session reopening");
        Require(SendDlgItemMessageW(groups, 1101, CB_GETCOUNT, 0, 0) == 1,
                "interrupted session group was omitted from the actual recovery wizard");
        if (dismiss)
          Require(Text(GetDlgItem(groups, 1102)).find(L"cannot be authenticated") != std::wstring::npos,
                  "corrupt saved intent did not retain its visible diagnostic");
        ChooseRecovery(groups);
        return RecoveryDialog(L"Choose saved-group recovery");
      };
      const auto confirm_choice = [&](HWND actions, int row, bool accept) {
        ChooseRecovery(actions, row);
        const auto confirm = RecoveryDialog(L"Confirm STFC Profiles repair");
        Require(GetDlgItem(confirm, IDYES) && GetDlgItem(confirm, IDNO)
                    && LOWORD(SendMessageW(confirm, DM_GETDEFID, 0, 0)) == IDNO,
                "saved-session action lacks a fresh Yes/No confirmation with default No");
        Require(panel_session_fixture::reservations == 0 && panel_session_fixture::restarts == 0
                    && panel_session_fixture::dismissals == 0,
                "saved-session action executed before its explicit confirmation");
        if (dismiss)
          Require(RecoveryTextContains(confirm, L"Set this saved group aside?"),
                  "intent dismissal was confused with a session restart confirmation");
        else
          Require(RecoveryTextContains(confirm, L"Fixture already reopened")
                      && RecoveryTextContains(confirm, L"Fixture stopped profile"),
                  "session confirmation lost the exact reviewed group");
        PostMessageW(confirm, WM_COMMAND, accept ? IDYES : IDNO, 0);
      };
      auto actions = choose_intent(menu);
      if (dismiss) {
        Require(SendDlgItemMessageW(actions, 1101, CB_GETCOUNT, 0, 0) == 1
                    && Row(GetDlgItem(actions, 1101), 0) == L"Set this saved group aside",
                "corrupt intent was offered as runnable reopen authority");
        confirm_choice(actions, 0, false);
        menu = RecoveryDialog(L"Repair Profiles");
        {
          std::lock_guard lock(panel_session_fixture::state_mutex);
          Require(panel_session_fixture::active_bytes == panel_session_fixture::intent_bytes
                      && panel_session_fixture::retained_bytes.empty(),
                  "declining dismissal changed the synthetic intent bytes");
        }
        Require(panel_session_fixture::dismissals == 0, "declining dismissal reached the destructive boundary");
        actions = choose_intent(menu);
        confirm_choice(actions, 0, true);
        menu = RecoveryDialog(L"Repair Profiles");
        Require(panel_session_fixture::dismissals == 1 && panel_session_fixture::reviews == 0
                    && panel_session_fixture::reservations == 0 && panel_session_fixture::restarts == 0
                    && panel_session_fixture::releases == 0,
                "corrupt-intent dismissal attempted reopening or reused shutdown authority");
        {
          std::lock_guard lock(panel_session_fixture::state_mutex);
          Require(panel_session_fixture::selected_id == panel_session_fixture::intent_id
                      && panel_session_fixture::retained_bytes == panel_session_fixture::intent_bytes
                      && panel_session_fixture::active_bytes.empty(),
                  "confirmed dismissal lost original bytes or selected a different synthetic intent");
        }
      } else {
        Require(SendDlgItemMessageW(actions, 1101, CB_GETCOUNT, 0, 0) == 2
                    && Row(GetDlgItem(actions, 1101), 0) == L"Review and reopen stopped members"
                    && Row(GetDlgItem(actions, 1101), 1) == L"Set this saved group aside",
                "healthy saved group lost its separate reopen and preserve-first dismissal choices");
        confirm_choice(actions, 0, true);
        HWND error = nullptr;
        Wait([&] {
          error = NamedFixtureWindow(L"#32770", L"STFC Profiles repair");
          return error && RecoveryAcknowledgement(error) && RecoveryTextContains(error, L"Some games couldn't reopen.")
                 && RecoveryTextContains(error, L"Fixture stopped profile: Fixture runtime admission refused this stopped member.");
        }, "per-row restart failure was silently treated as successful recovery");
        Require(panel_session_fixture::reviews == 1 && panel_session_fixture::reservations == 1
                    && panel_session_fixture::restarts == 1 && panel_session_fixture::releases == 1
                    && !panel_session_fixture::reserved,
                "reopen recovery skipped fresh review/reservation or leaked its ownership");
        {
          std::lock_guard lock(panel_session_fixture::state_mutex);
          const auto& plan = panel_session_fixture::final_plan;
          Require(panel_session_fixture::selected_id == panel_session_fixture::intent_id && plan.sessions.size() == 2
                      && plan.sessions.at(0).phase == "ready"
                      && plan.sessions.at(0).restarted_process_id == 4242
                      && plan.sessions.at(0).restarted_started == 42001
                      && plan.sessions.at(1).phase == "restart-failed"
                      && panel_session_fixture::active_bytes == panel_session_fixture::intent_bytes,
                  "partial reopen lost successful-member identity or the retryable saved group");
        }
        PostMessageW(error, WM_COMMAND, GetDlgCtrlID(RecoveryAcknowledgement(error)), 0);
        menu = RecoveryDialog(L"Repair Profiles");
      }
      Require(panel_session_fixture::closes == 0 && panel_session_fixture::applies == 0
                  && admissions == 0 && launches == 0 && recovery_attempts == 0,
              "session recovery entered game closure/apply/launch or unrelated catalog mutation");
      PostMessageW(menu, WM_COMMAND, IDCANCEL, 0);
      Wait([&] { return IsWindowEnabled(window) && IsWindowEnabled(GetDlgItem(window, 106)); },
           "session recovery did not return to its picker");
      Unshifted(window, geometry);
      PostMessageW(window, WM_CLOSE, 0, 0);
    } catch (...) {
      CloseRecoveryDialogs();
      if (window) PostMessageW(window, WM_CLOSE, 0, 0);
      throw;
    }
  });
  stfc::profiles::ShowWindowsLauncher(game.path, [] {
    ++admissions;
    throw std::runtime_error("Session recovery fixture unexpectedly attempted a real game launch.");
    return std::unique_ptr<stfc::profiles::LauncherAdmission>{};
  });
  controller.get();
  std::cout << "Native saved-session recovery case passed: " << mode << '\n';
}

void DirectSessionRecoveryCase() {
  DisposableGame game;
  panel_session_fixture::Reset(false, game.path);
  auto controller = std::async(std::launch::async, [&] {
    HWND review = nullptr;
    try {
      review = RecoveryDialog(L"Reopen games");
      const auto rows = Text(GetDlgItem(review, 1102));
      Require(rows.find(L"Fixture already reopened — Already running") != std::wstring::npos &&
                  rows.find(L"Fixture stopped profile — Will reopen") != std::wstring::npos,
              "Direct review did not distinguish running games from the games it will reopen.");
      Require(LOWORD(SendMessageW(review, DM_GETDEFID, 0, 0)) == IDCANCEL &&
                  panel_session_fixture::reservations == 0 && panel_session_fixture::restarts == 0,
              "Direct review started without consent or made Reopen the default action.");
      Require(stfc::profiles::ShowExistingWindowsMaintenance(game.path),
              "Opening the window again could not reveal the active review.");
      PostMessageW(review, WM_COMMAND, IDOK, 0);
    } catch (...) {
      if (review)
        PostMessageW(review, WM_COMMAND, IDCANCEL, 0);
      throw;
    }
  });
  const auto result = stfc::profiles::ShowWindowsInterruptedReopen(game.path, panel_session_fixture::intent_id);
  controller.get();
  Require(result.starts_with("1 of 2 games are running.") && panel_session_fixture::reviews == 1 &&
              panel_session_fixture::reservations == 1 && panel_session_fixture::restarts == 1 &&
              panel_session_fixture::releases == 1 && panel_session_fixture::closes == 0 &&
              panel_session_fixture::applies == 0,
          "Direct review lost its partial result or used more than reopen-only authority.");
  std::cout << "Native direct reopen review kept the running game and reported the failed reopen\n";
}
void ConsolidatedCase() {
  using namespace stfc::profiles;
  DisposableGame game, other_game;
  const auto utf8 = game.path.u8string();
  expected_game.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
  allow_inspection = true;
  ui_thread = GetCurrentThreadId();
  ProducerFixture producer;
  producer.secondary_available = true;
  producer.recommended = false;
  auto options = producer.Options();
  options.show_restore_button = false;
  options.require_explicit_choice = true;
  const auto never_admit = [] {
    ++admissions;
    throw std::runtime_error("Consolidated maintenance entered game launch admission.");
    return std::unique_ptr<LauncherAdmission>{};
  };
  auto controller = std::async(std::launch::async, [&] {
    HWND window = nullptr;
    try {
      HWND panel = nullptr;
      Wait([&] { window = FixtureWindow(); panel = window ? EmbeddedPanel(window) : nullptr;
                 return panel && IsWindowVisible(panel) && GetDlgItem(panel, 503); },
           "initial Mod page was not selected");
      PanelReady(panel);
      const auto geometry = Bounds(window);
      Require(Text(GetDlgItem(window, 113)) == L"Play" && Text(GetDlgItem(window, 114)) == L"Mod",
              "consolidated navigation does not use Play and Mod");
      Require(requests == 0 && admissions == 0 && launches == 0,
              "initial Mod opened profile discovery or launch admission");
      Require(SendDlgItemMessageW(panel, 503, CB_GETCURSEL, 0, 0) == CB_ERR &&
                  !IsWindowEnabled(GetDlgItem(panel, 507)) && !IsWindowEnabled(GetDlgItem(panel, 504)),
              "unrecommended version was implicitly selected");
      Capture(window, L"STFC_UI_FIXTURE_VERSION_PROMPT_CAPTURE");
      SendMessageW(panel, WM_COMMAND, 507, 0);
      Require(producer.installations == 0, "empty version selection reached the installation producer");
      Require(IsWindowVisible(GetDlgItem(panel, 509)) && Text(GetDlgItem(panel, 509)) == L"Fix shortcuts",
              "fixed secondary action did not replace the legacy restore button");
      ShowWindowsLauncher(game.path, never_admit, {}, &options);
      Require(FixtureWindow() == window && IsWindowVisible(panel),
              "repeat Play opened another window or interrupted the Mod page");
      ShowWindowsLauncher(game.path, never_admit, {}, &options, WindowsLauncherPage::Mod);
      ShowWindowsMaintenancePanel(game.path, options);
      Require(FixtureWindow() == window && !NamedFixtureWindow(L"STFCProfilesMaintenancePanelV1"),
              "repeat Mod or legacy repair opened a competing view");
      Require(!ShowExistingWindowsMaintenanceView(other_game.path, "launcher") &&
                  !ShowExistingWindowsMaintenanceView(other_game.path, "repair"),
              "another physical installation matched this launcher's reveal aliases");
      WindowsMaintenancePresentation other(other_game.path, "launcher", "repair");
      Require(!other.Existing(), "another physical installation reused this launcher's gate");
      PanelUnshifted(window, geometry);

      PanelSelect(panel, 2);
      SendMessageW(panel, WM_COMMAND, 504, 0);
      Require(!IsWindowEnabled(GetDlgItem(panel, 504)) && !IsWindowVisible(GetDlgItem(panel, 514)) &&
                  IsWindowEnabled(GetDlgItem(panel, 507)) &&
                  Text(GetDlgItem(panel, 516)).find(L"unavailable") != std::wstring::npos,
              "version without notes hid the installation action or advertised a reader");
      PanelSelect(panel, 3);
      SendMessageW(panel, WM_COMMAND, 504, 0);
      Require(!IsWindowEnabled(GetDlgItem(panel, 504)) && !IsWindowVisible(GetDlgItem(panel, 514)) &&
                  IsWindowEnabled(GetDlgItem(panel, 507)) && Text(GetDlgItem(panel, 516)) == L"Local backup only.",
              "local backup masqueraded as a published version with release notes");

      PostMessageW(panel, WM_COMMAND, 509, 0);
      Confirmation(L"Confirm action", false);
      Require(producer.secondary_calls == 0 && producer.restorations == 0,
              "declined secondary confirmation executed an action");
      PostMessageW(panel, WM_COMMAND, 509, 0);
      Confirmation(L"Confirm action", true);
      Wait([&] { return producer.secondary_calls == 1; });
      PanelReady(panel);
      Require(Text(GetDlgItem(panel, 505)).starts_with(L"Fixture secondary action completed"),
              "completed operation outcome was hidden after installation details");
      PanelUnshifted(window, geometry);

      PanelSelect(panel, 0);
      producer.offline = true;
      producer.fail_install = true;
      PostMessageW(panel, WM_COMMAND, 507, 0);
      Confirmation(L"Confirm installation", true);
      Wait([&] { return producer.installations == 1 && producer.needs_reopen; });
      PanelReady(panel);
      Require(SendDlgItemMessageW(panel, 503, CB_GETCOUNT, 0, 0) == 0 &&
                  IsWindowEnabled(GetDlgItem(panel, 509)) && Text(GetDlgItem(panel, 509)) == L"Reopen games" &&
                  Text(GetDlgItem(panel, 505)).starts_with(L"Fixture install completed; some games need reopening."),
              "operation exception or offline history hid the freshly inspected recovery action");
      Capture(window, L"STFC_UI_FIXTURE_EMPTY_VERSIONS_CAPTURE");
      CheckPanelReader(window, panel, producer, geometry, 512,
                       {L"some games need reopening.", L"Release discovery unavailable"});
      PostMessageW(panel, WM_COMMAND, 509, 0);
      Wait([&] { return producer.secondary_calls == 2; });
      PanelReady(panel);
      Require(producer.restorations == 0 && producer.installations == 1,
              "one-click recovery executed a legacy restore or repeated installation");
      PanelUnshifted(window, geometry);

      reply_mode = 1;
      SendMessageW(window, WM_COMMAND, 113, 0);
      Wait([&] { return !IsWindowVisible(panel) && IsWindowEnabled(GetDlgItem(window, 106)) &&
                        Text(GetDlgItem(window, 107)).find(L"Long picker diagnostic") != std::wstring::npos; },
           "Play did not expose the catalog failure");
      Require(IsWindowEnabled(GetDlgItem(window, 115)) && Text(GetDlgItem(window, 115)) == L"Find or repair a profile",
              "profile recovery is unavailable after catalog discovery fails");
      ShowWindowsLauncher(game.path, never_admit, {}, &options, WindowsLauncherPage::Mod);
      Require(IsWindowVisible(panel), "Mod entry did not select the existing launcher from Play");
      PanelUnshifted(window, geometry);

      reply_mode = 0;
      managed = Managed::Active;
      for (const int answer : {IDCANCEL, IDOK}) {
        SendMessageW(window, WM_COMMAND, 113, 0);
        Wait([&] { return !IsWindowVisible(panel) && IsWindowEnabled(GetDlgItem(window, 106)) &&
                          SendDlgItemMessageW(window, 101, CB_GETCOUNT, 0, 0) == 4; });
        Select(window, 3);
        PostMessageW(GetDlgItem(window, 119), BM_CLICK, 0, 0);
        const auto dialog = RecoveryDialog(L"Archive profile?");
        Require(ShowExistingWindowsMaintenanceView(game.path, "repair") && !IsWindowVisible(panel) &&
                    IsWindow(dialog) && changes == 0, "Mod shortcut interrupted archive confirmation");
        PostMessageW(dialog, WM_COMMAND, answer, 0);
        Wait([&] { return !IsWindow(dialog) && IsWindowVisible(panel); },
             "deferred Mod shortcut did not reveal the panel");
        Require(answer == IDCANCEL ? changes == 0 && managed == Managed::Active
                                   : changes == 1 && managed == Managed::Archived && archived_reads > 0,
                "deferred Mod shortcut changed or dropped the archive decision");
      }
      Require(admissions == 0 && launches == 0, "maintenance navigation launched a game");
      PostMessageW(window, WM_CLOSE, 0, 0);
    } catch (...) {
      CloseRecoveryDialogs();
      CloseFixture(window, producer);
      throw;
    }
  });
  ShowWindowsLauncher(game.path, never_admit, {}, &options, WindowsLauncherPage::Mod);
  controller.get();
  Require(!ShowExistingWindowsMaintenanceView(game.path, "launcher") &&
              !ShowExistingWindowsMaintenanceView(game.path, "repair"),
          "closed consolidated launcher left a reveal alias active");
  std::cout << "Consolidated launcher: initial Mod, single view, aliases, offline recovery, consent and catalog failure passed\n";
}
void RunPanelCases() {
  wchar_t executable[32768]{};
  Require(GetModuleFileNameW(nullptr, executable, 32768) != 0,
          "fixture executable unavailable");
  for (const auto *mode :
       {L"consolidated", L"controls", L"busy", L"offline", L"standalone", L"prereleases", L"prereleases-standalone", L"recovery-cancel",
        L"recovery-diagnostic", L"recovery-slow", L"recovery-keep-no",
        L"recovery-keep-yes", L"recovery-stale", L"recovery-session-failure", L"recovery-session-dismiss",
        L"recovery-session-direct"}) {
    const auto prefix = std::wstring_view(mode).starts_with(L"recovery-")
                            ? L" --"
                            : L" --panel-";
    std::wstring command =
        L"\"" + std::wstring(executable) + L"\"" + prefix + mode;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    Require(CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE,
                           0, nullptr, nullptr, &startup, &process),
            "could not launch disposable maintenance fixture");
    CloseHandle(process.hThread);
    const auto waited = WaitForSingleObject(process.hProcess, 60000);
    if (waited != WAIT_OBJECT_0) {
      TerminateProcess(process.hProcess, 90);
      WaitForSingleObject(process.hProcess, 2000);
      CloseHandle(process.hProcess);
      throw std::runtime_error(
          "disposable maintenance fixture exceeded its bounded timeout");
    }
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    Require(code == 0, "disposable maintenance fixture failed");
  }
}
} // namespace

int main(int argc, char** argv) try {
  if (argc == 2 && std::string_view(argv[1]).starts_with("--recovery-")) {
    const auto mode = std::string_view(argv[1]).substr(11);
    if (mode == "session-direct") DirectSessionRecoveryCase();
    else if (mode.starts_with("session-")) SessionRecoveryCase(mode.substr(8));
    else RecoveryCase(mode);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]).starts_with("--panel-")) {
    const auto mode = std::string_view(argv[1]).substr(8);
    if (mode == "consolidated") ConsolidatedCase();
    else PanelCase(mode);
    return 0;
  }
  PickerWorkAreaMatrix();
  MaintenancePanelWorkAreaMatrix();
  DisposableGame game;
  const auto utf8 = game.path.u8string();
  expected_game.assign(reinterpret_cast<const char*>(utf8.data()), utf8.size());
  ui_thread = GetCurrentThreadId();
  auto controller = std::async(std::launch::async, [] {
    HWND window = nullptr;
    try {
      Wait([&] {
        window = FixtureWindow();
        return window && GetDlgItem(window, 107) && inspecting.load();
      });
      const auto geometry = Bounds(window);
      Require(!(GetWindowLongPtrW(window, GWL_STYLE) & (WS_THICKFRAME | WS_MAXIMIZEBOX)),
              "picker window can resize independently of its fixed layout");
      const auto combo = GetDlgItem(window, 101), play = GetDlgItem(window, 103), refresh = GetDlgItem(window, 106);
      Require(!IsWindowEnabled(play) && launches == 0 && admissions == 0, "loading admitted a launch");
      Capture(window, L"STFC_UI_FIXTURE_LOADING_CAPTURE");
      allow_inspection = true;
      Wait([&] { return IsWindowEnabled(refresh) && SendMessageW(combo, CB_GETCOUNT, 0, 0) == 3; });
      Unshifted(window, geometry);
      FitsCurrentWorkArea(window, {101, 102, 103, 104, 105, 106, 107, 110, 112});
      CopyableInstallationFooter(window);
      Unshifted(window, geometry);
      PresentationEventsStayFixed(window, geometry);
      SameDpiMonitorMoves(window, geometry);
      RejectedDpiKeepsPresentation(window, geometry);
      const auto previous_requests = requests.load();
      SendMessageW(refresh, BM_CLICK, 0, 0);
      Wait(
          [&] {
            return requests > previous_requests && IsWindowEnabled(refresh) &&
                   Text(GetDlgItem(window, 107)).find(L"existing Windows login") != std::wstring::npos;
          },
          "picker did not recover through ordinary Refresh after a rejected DPI transition");
      Unshifted(window, geometry);
      Require(IsWindowEnabled(play) && SendMessageW(combo, CB_GETCURSEL, 0, 0) == 0,
              "ordinary launch was not the initial explicit row");
      for (int id = 101; id != 107; ++id)
        Require(GetWindowLongPtrW(GetDlgItem(window, id), GWL_STYLE) & WS_TABSTOP,
                "interactive picker control is not keyboard reachable");
      Require(GetNextDlgTabItem(window, nullptr, FALSE) != nullptr, "picker has no native keyboard traversal");
      ProfileManagement(window, geometry);
      Select(window, 1);
      Require(IsWindowEnabled(play) && Text(GetDlgItem(window, 102)).size() == 40,
              "long Unicode profile selection was lost or truncated");
      Unshifted(window, geometry);
      Capture(window);
      Select(window, 2);
      Require(!IsWindowEnabled(play), "running profile was launchable");
      Unshifted(window, geometry);
      Select(window, 1);
      Require((GetWindowLongPtrW(play, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
              "primary action did not use its accessible native owner-drawn button");
      Focus(combo);
      TabTo(window, play);
      Require((GetWindowLongPtrW(play, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
              "native Tab navigation converted the owner-drawn primary button style");
      PostMessageW(play, WM_KEYDOWN, VK_RETURN, 0);
      Wait([&] { return IsWindowEnabled(refresh) && launches == 1 && !IsWindowEnabled(play); },
           "native Enter did not activate the selected primary action");
      Require(admissions == 1, "launch admission did not stay explicit");
      Unshifted(window, geometry);
      QuietOrdinaryChanges(window, geometry);
      QuietSessionChanges(window, geometry);
      pause_refresh = true;
      refresh_waiting = false;
      const auto quiet_before = quiet_requests.load();
      SendMessageW(window, WM_ACTIVATE, WA_ACTIVE, 0);
      Wait([&] { return refresh_waiting.load() && quiet_requests > quiet_before; });
      const auto explicit_before = default_requests.load();
      SendMessageW(refresh, BM_CLICK, 0, 0);
      Require(!IsWindowEnabled(play), "refresh loading admitted a launch");
      Unshifted(window, geometry);
      allow_refresh = true;
      Wait([&] { return IsWindowEnabled(refresh) && default_requests > explicit_before; });
      Unshifted(window, geometry);
      reply_mode = 1;
      SendMessageW(refresh, BM_CLICK, 0, 0);
      Wait([&] {
        return IsWindowEnabled(refresh) &&
               Text(GetDlgItem(window, 107)).find(L"Long picker diagnostic") != std::wstring::npos;
      });
      Require(!IsWindowEnabled(play) && Text(GetDlgItem(window, 107)).size() > 1000,
              "long picker failure was not retained for reading");
      const auto status_style = GetWindowLongPtrW(GetDlgItem(window, 107), GWL_STYLE);
      Require((status_style & ES_READONLY) && (status_style & ES_MULTILINE) && (status_style & WS_VSCROLL),
              "long diagnostic is not in a fixed scrollable read-only multiline control");
      ScrollableDiagnostic(GetDlgItem(window, 107));
      const auto error_text = Text(GetDlgItem(window, 107));
      const auto error_line = SendDlgItemMessageW(window, 107, EM_GETFIRSTVISIBLELINE, 0, 0);
      const auto failed_quiet = quiet_requests.load();
      reply_mode = 0;
      externally_running = true;
      Wait([&] { return quiet_requests >= failed_quiet + 2; });
      Require(Text(GetDlgItem(window, 107)) == error_text &&
                  SendDlgItemMessageW(window, 107, EM_GETFIRSTVISIBLELINE, 0, 0) == error_line &&
                  !IsWindowEnabled(play),
              "quiet session updates replaced or scrolled an explicit error diagnostic");
      Capture(window, L"STFC_UI_FIXTURE_DIAGNOSTIC_CAPTURE");
      Unshifted(window, geometry);
      reply_mode = 2;
      SendMessageW(refresh, BM_CLICK, 0, 0);
      Wait([&] { return IsWindowEnabled(refresh) && SendMessageW(combo, CB_GETCOUNT, 0, 0) == 0; });
      Require(!IsWindowEnabled(play), "empty catalog was launchable");
      Unshifted(window, geometry);
      reply_mode = 0;
      Wait([&] {
        return IsWindowEnabled(refresh) && SendMessageW(combo, CB_GETCOUNT, 0, 0) == 3 &&
               IsWindowEnabled(play);
      },
           "quiet catalog recovery did not restore rows and Play");
      Select(window, 1);
      Require(IsWindowEnabled(GetDlgItem(window, 105)), "quiet catalog recovery did not restore named Rename");
      Unshifted(window, geometry);
      Require(launches == 1 && admissions == 1, "inspection or selection launched another game");
      PostMessageW(window, WM_CLOSE, 0, 0);
    } catch (...) {
      allow_inspection = true;
      allow_refresh = true;
      CloseRecoveryDialogs();
      if (window && IsWindow(window)) {
        try {
          Wait([&] { return !IsWindow(window) || IsWindowEnabled(GetDlgItem(window, 106)); });
        } catch (...) {
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
      }
      throw;
    }
  });
  stfc::profiles::windows_ui::RunPicker(game.path, [] {
    Require(GetCurrentThreadId() != ui_thread.load(), "admission ran on the UI thread");
    ++admissions;
    return std::make_unique<Admission>();
  }, {}, nullptr, stfc::profiles::WindowsLauncherPage::Play, FolderSink);
  controller.get();
  std::cout << "Native picker geometry passed: loading, ordinary, Unicode, running, launch, refresh, long error, empty "
               "and recovery\n";
  RunPanelCases();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
