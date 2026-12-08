#include "../src/maintenance_plan.h"
// Native view fixture with a disposable coordinator sink. Only temporary fixture
// directories and fixture process identities are inspected. Installed game
// files, the real catalog and account data are never inspected or changed.
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/catalog.h"
#include "../adapters/windows_launcher/layout.h"
#include <Windows.h>
#include <gdiplus.h>
#include <commctrl.h>
#include <atomic>
#include <array>
#include <future>
#include <iostream>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace stfc::profiles;
using namespace std::chrono_literals;
std::atomic_int accepted = 0, applies = 0, finalized = 0, starts = 0, retries = 0, reservations = 0;
std::atomic_int releases = 0, refreshes = 0, closes = 0;
std::atomic_int inspections = 0, reserve_attempts = 0;
std::atomic_int presentations = 0;
std::atomic<DWORD> ui_thread = 0;
std::atomic_bool inspected = false, allow_inspection = false;
std::atomic_bool progress_waiting = false, allow_progress = false;
std::string fixture_mode;
struct FixtureDirectories {
  std::filesystem::path root, game, other;
  FixtureDirectories() {
    wchar_t temporary[32768]{};
    if (!GetTempPathW(32768, temporary))
      throw std::runtime_error("fixture temporary directory unavailable");
    root = std::filesystem::canonical(temporary) /
           (L"stfc-maintenance-ui-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    game = root / L"game";
    other = root / L"other-game";
    std::filesystem::create_directories(game);
    std::filesystem::create_directory(other);
  }
  ~FixtureDirectories() {
    std::error_code error;
    std::filesystem::remove(game, error);
    std::filesystem::remove(other, error);
    std::filesystem::remove(root, error);
  }
};
FixtureDirectories& Directories() { static FixtureDirectories directories; return directories; }
const std::filesystem::path& FixtureGame() { return Directories().game; }
const std::filesystem::path& OtherFixtureGame() { return Directories().other; }
void Require(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}
void Worker() { Require(GetCurrentThreadId() != ui_thread.load(), "operation ran on UI thread"); }
template <class Predicate> void Wait(Predicate&& predicate, const char* message = "native view fixture timed out") {
  for (int attempt = 0; attempt != 400; ++attempt) {
    if (predicate())
      return;
    std::this_thread::sleep_for(20ms);
  }
  throw std::runtime_error(message);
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
  std::array<LRESULT, 5> columns{};
};
bool Equal(const RECT& a, const RECT& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
Geometry Bounds(HWND window) {
  Geometry geometry;
  Require(GetWindowRect(window, &geometry.outer) && GetClientRect(window, &geometry.client),
          "window bounds were unavailable");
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
  for (int index = 0; index != 5; ++index)
    geometry.columns[index] = SendMessageW(GetDlgItem(window, 201), LVM_GETCOLUMNWIDTH, index, 0);
  return geometry;
}
void Unshifted(HWND window, const Geometry& expected, const char* phase = "state") {
  const auto actual = Bounds(window);
  Require(Equal(expected.outer, actual.outer) && Equal(expected.client, actual.client),
          "state changed the window size or position");
  Require(expected.controls.size() == actual.controls.size(), "state inserted or removed a layout control");
  for (const int id : {206, 207, 208})
    Require((GetWindowLongPtrW(GetDlgItem(window, id), GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
            "session button style changed during native dialog navigation or a state transition");
  Require(expected.columns == actual.columns, "state resized session columns to their contents");
  for (const auto& [control, rect] : expected.controls) {
    const auto found = actual.controls.find(control);
    if (found == actual.controls.end() || !Equal(rect, found->second)) {
      std::cerr << "Geometry phase: " << phase << '\n';
      wchar_t kind[80]{};
      GetClassNameW(control, kind, 80);
      std::wcerr << L"Moved control " << GetDlgCtrlID(control) << L" (" << kind << L"): " << rect.left << L","
                 << rect.top << L"," << rect.right << L"," << rect.bottom;
      if (found != actual.controls.end())
        std::wcerr << L" -> " << found->second.left << L"," << found->second.top << L"," << found->second.right << L","
                   << found->second.bottom;
      std::wcerr << L'\n';
      throw std::runtime_error("state moved or resized a control");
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
  const auto path = GetDlgItem(window, 209), primary = GetDlgItem(window, 206);
  wchar_t kind[32]{};
  GetClassNameW(path, kind, 32);
  const auto style = GetWindowLongPtrW(path, GWL_STYLE);
  Require(std::wstring_view(kind) == L"Edit" && (style & ES_READONLY) && (style & ES_AUTOHSCROLL) &&
              (style & WS_TABSTOP) && Text(path) == FixtureGame(),
          "session installation footer is not a copyable read-only native text field");
  Require(GetNextDlgTabItem(window, primary, FALSE) == path,
          "session installation footer does not follow the primary action in Tab order");
  Focus(primary);
  TabTo(window, path);
  SendMessageW(path, EM_SETSEL, 0, -1);
  DWORD start = 0, end = 0;
  SendMessageW(path, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
  Require(start == 0 && end == Text(path).size(), "session installation path cannot be selected for copying");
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
          "session installation path is not in the shared bottom footer slot");
  for (const int id : {206, 207, 208}) {
    RECT action{};
    GetWindowRect(GetDlgItem(window, id), &action);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&action), 2);
    Require(action.bottom <= footer.top, "session action overlaps the installation footer");
  }
}
void PresentationEventsStayFixed(HWND window, const Geometry& expected) {
  SendMessageW(window, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
  Unshifted(window, expected, "WM_SETTINGCHANGE");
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
  Unshifted(window, expected, "WM_DPICHANGED");
  WINDOWPOS unchanged{window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE};
  SendMessageW(window, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&unchanged));
  Unshifted(window, expected, "same-work-area WM_WINDOWPOSCHANGED");
}
void RejectedDpiKeepsPresentation(HWND window, const Geometry& expected) {
  std::map<HWND, HFONT> fonts;
  for (const auto& [control, rect] : expected.controls) {
    const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    if (font)
      fonts.emplace(control, font);
  }
  Require(!fonts.empty(), "session fixture did not expose native fonts");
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
  Unshifted(window, expected, "rejected WM_DPICHANGED");
  for (const auto& [control, font] : fonts) {
    LOGFONTW description{};
    Require(reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)) == font &&
                GetObjectW(font, sizeof(description), &description) == sizeof(description),
            "rejected session DPI transition replaced or invalidated a live control font");
  }
  Require(Text(GetDlgItem(window, 203)).find(L"display scale") != std::wstring::npos,
          "rejected session DPI transition did not explain the unsupported display scale");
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
      FitsCurrentWorkArea(window, {201, 202, 203, 204, 205, 206, 207, 208, 209, 210});
      const auto moved = Bounds(window);
      WINDOWPOS unchanged{window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE};
      SendMessageW(window, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&unchanged));
      Unshifted(window, moved, "same-work-area notification after monitor move");
      ++checked;
    }
    Require(SetWindowPos(window, nullptr, original.left, original.top, original.right - original.left,
                         original.bottom - original.top, SWP_NOZORDER | SWP_NOACTIVATE),
            "fixture monitor restore failed");
    std::cout << "Session same-DPI monitor moves checked: " << checked << '\n';
  }
  Unshifted(window, expected, "restored original monitor");
}
void FixedHeaderGestures(HWND window, const Geometry& expected) {
  const auto header = reinterpret_cast<HWND>(SendMessageW(GetDlgItem(window, 201), LVM_GETHEADER, 0, 0));
  Require(header != nullptr, "session table header was unavailable");
  RECT first{};
  Require(SendMessageW(header, HDM_GETITEMRECT, 0, reinterpret_cast<LPARAM>(&first)),
          "session table divider bounds were unavailable");
  const auto divider = MAKELPARAM(first.right - 1, (first.top + first.bottom) / 2);
  const auto dragged = MAKELPARAM(first.right + 80, (first.top + first.bottom) / 2);
  SendMessageW(header, WM_MOUSEMOVE, 0, divider);
  SendMessageW(header, WM_LBUTTONDOWN, MK_LBUTTON, divider);
  SendMessageW(header, WM_MOUSEMOVE, MK_LBUTTON, dragged);
  SendMessageW(header, WM_LBUTTONUP, 0, dragged);
  Unshifted(window, expected);
  SendMessageW(header, WM_MOUSEMOVE, 0, divider);
  SendMessageW(header, WM_LBUTTONDBLCLK, MK_LBUTTON, divider);
  SendMessageW(header, WM_LBUTTONUP, 0, divider);
  Unshifted(window, expected);
}
void MaintenanceFooterContract(const stfc::profiles::windows_ui::MaintenanceLayout& layout) {
  const auto path = layout.installation;
  Require(path.x == 24 && path.y == layout.height - 24 && path.width == layout.width - 48 && path.height == 16,
          "session layout does not use the shared bottom installation slot");
  Require(path.y >= layout.footer && layout.primary.y + layout.primary.height <= path.y &&
              layout.cancel.y + layout.cancel.height <= path.y && layout.refresh.y + layout.refresh.height <= path.y,
          "session actions or header path invade the installation footer");
  const auto bounded = [&](stfc::profiles::windows_ui::Box box) {
    Require(box.x >= 0 && box.y >= 0 && box.width > 0 && box.height > 0 && box.x + box.width <= layout.width &&
                box.y + box.height <= layout.height,
            "session boundary layout clips a control");
  };
  for (const auto box : {path, layout.summary, layout.table, layout.status_label, layout.status, layout.progress,
                         layout.reopen, layout.refresh, layout.cancel, layout.primary})
    bounded(box);
  for (const auto box : layout.cards)
    bounded(box);
}
void MaintenanceWorkAreaMatrix() {
  using namespace stfc::profiles::windows_ui;
  constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  for (const auto work : {SIZE{1366, 768}, SIZE{1920, 1080}}) {
    for (const auto percent : {125, 150, 175, 200}) {
      const auto dpi = static_cast<UINT>(96 * percent / 100);
      RECT frame{};
      Require(AdjustWindowRectExForDpi(&frame, style, FALSE, WS_EX_APPWINDOW, dpi),
              "virtual session frame metrics unavailable");
      const auto frame_width = frame.right - frame.left, frame_height = frame.bottom - frame.top;
      const auto work_height = work.cy - MulDiv(48, dpi, 96);
      const auto available =
          AvailableForWorkArea({20, 30, 20 + work.cx, 30 + work_height}, dpi, frame_width, frame_height);
      const MaintenanceLayout layout(available);
      MaintenanceFooterContract(layout);
      Require(layout.width <= available.width && layout.height <= available.height,
              "chosen session client exceeds the available work area");
      const auto client_width = std::min(MulDiv(layout.width, dpi, 96), static_cast<int>(work.cx - frame_width));
      const auto client_height = std::min(MulDiv(layout.height, dpi, 96), static_cast<int>(work_height - frame_height));
      const auto visible = [&](Box box) {
        Require(box.x >= 0 && box.y >= 0 && box.width > 0 && box.height > 0,
                "session fitted layout produced a missing or inverted control");
        Require(MulDiv(box.x, dpi, 96) + MulDiv(box.width, dpi, 96) <= client_width &&
                    MulDiv(box.y, dpi, 96) + MulDiv(box.height, dpi, 96) <= client_height,
                "session fitted layout clips a control at the selected scale");
      };
      for (const auto box : {layout.installation, layout.summary, layout.table, layout.status_label, layout.status,
                             layout.progress, layout.reopen, layout.refresh, layout.cancel, layout.primary})
        visible(box);
      for (const auto box : layout.cards)
        visible(box);
      int columns = 0;
      for (const auto width : layout.columns) {
        Require(width > 0, "fitted session column disappeared");
        columns += width;
      }
      Require(columns <= layout.table.width - 12, "fitted session columns consume the reserved scroll rail");
      Require(layout.refresh.x + layout.refresh.width <= layout.cancel.x &&
                  layout.cancel.x + layout.cancel.width <= layout.primary.x,
              "session fitted footer actions overlap");
      Require(layout.status.y + layout.status.height <= layout.progress.y &&
                  layout.progress.y + layout.progress.height <= layout.reopen.y &&
                  layout.reopen.y + layout.reopen.height <= layout.footer && layout.primary.y >= layout.footer &&
                  layout.cancel.y >= layout.footer && layout.refresh.y >= layout.footer,
              "session fitted status, reopening choice and footer regions overlap");
    }
  }
  MaintenanceFooterContract(MaintenanceLayout(ClientSize{440, 288}));
  bool refused = false;
  try {
    (void)MaintenanceLayout(ClientSize{440, 287});
  } catch (const std::exception&) {
    refused = true;
  }
  Require(refused, "unusable session height produced a clipped window instead of a refusal");
  std::cout << "Session work-area matrix passed: 1366x768/1920x1080 at125/150/175/200 percent\n";
}
std::string LongError() {
  std::string text = "Long fixture error: ";
  for (int i = 0; i != 36; ++i)
    text += "A long diagnostic with Unicode \xe6\x98\x9f and a supported recovery instruction. ";
  return text;
}
HWND FixtureWindow() {
  for (auto window = GetTopWindow(nullptr); window; window = GetNextWindow(window, GW_HWNDNEXT)) {
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    wchar_t name[80]{};
    GetClassNameW(window, name, 80);
    if (process == GetCurrentProcessId() && std::wstring_view(name) == L"STFCProfilesMaintenanceV1")
      return window;
  }
  return nullptr;
}
std::uint64_t Started() {
  FILETIME created{}, exited{}, kernel{}, user{};
  Require(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user), "fixture process identity unavailable");
  return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}
DWORD FixtureChild(std::wstring arguments, bool hidden = false) {
  wchar_t executable[32768]{};
  Require(GetModuleFileNameW(nullptr, executable, 32768), "fixture executable unavailable");
  auto command = L"\"" + std::wstring(executable) + L"\" " + arguments;
  STARTUPINFOW startup{sizeof(startup)};
  if (hidden) {
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
  }
  PROCESS_INFORMATION child{};
  Require(CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                         &startup, &child), "external reveal fixture could not start");
  struct Child {
    HANDLE process, thread;
    ~Child() { CloseHandle(thread); CloseHandle(process); }
  } handles{child.hProcess, child.hThread};
  if (WaitForSingleObject(child.hProcess, 5000) != WAIT_OBJECT_0) {
    TerminateProcess(child.hProcess, 199);
    WaitForSingleObject(child.hProcess, 5000);
    throw std::runtime_error("external reveal fixture did not exit");
  }
  DWORD result = 0;
  Require(GetExitCodeProcess(child.hProcess, &result), "fixture child exit status unavailable");
  return result;
}
void ExternalReveal(std::uint64_t started, const wchar_t* game, bool expected, const wchar_t* kind = L"sessions") {
  const auto result = FixtureChild(L"--reveal-fixture " + std::to_wstring(GetCurrentProcessId()) + L" " +
                                    std::to_wstring(started) + L" \"" + game + L"\" " + kind);
  Require(result == (expected ? 0u : 1u),
          "external reveal did not honor its installation/process guard");
}
void ContendedViewGate(const WindowsMaintenanceOptions& options) {
  std::promise<void> ready;
  auto ready_future = ready.get_future();
  std::jthread owner([&](std::stop_token stop) {
    try {
      WindowsMaintenancePresentation presentation(FixtureGame(), "sessions");
      Require(!presentation.Existing(), "fixture view gate unexpectedly reused a view");
      ready.set_value();
      while (!stop.stop_requested())
        std::this_thread::sleep_for(10ms);
    } catch (...) { ready.set_exception(std::current_exception()); }
  });
  ready_future.get();
  bool refused = false;
  try {
    (void)ShowWindowsMaintenance(L"C:/fixture/catalog", FixtureGame(), options);
  } catch (const std::runtime_error& error) {
    refused = std::string_view(error.what()).find("Another maintenance window") != std::string_view::npos;
  }
  Require(refused && !FixtureWindow() && !inspected && !presentations && !accepted && !reservations && !closes &&
              !applies && !starts,
          "contended view gate started another window or operation");
}
void SameThreadViewGate() {
  {
    WindowsMaintenancePresentation first(FixtureGame(), "sessions");
    Require(!first.Existing(), "first pre-attachment view unexpectedly reused another view");
    bool refused = false;
    try {
      WindowsMaintenancePresentation second(FixtureGame(), "sessions");
    } catch (const std::runtime_error& error) {
      refused = std::string_view(error.what()).find("Another maintenance window") != std::string_view::npos;
    }
    Require(refused && !FixtureWindow() && !inspected && !presentations && !accepted && !reservations &&
                !closes && !applies && !starts,
            "same-thread pre-attachment construction recursively acquired the same view gate");
    WindowsMaintenancePresentation other_kind(FixtureGame(), "repair");
    Require(!other_kind.Existing(), "reentrant guard blocked a different view kind");
  }
  WindowsMaintenancePresentation reacquired(FixtureGame(), "sessions");
  Require(!reacquired.Existing(), "destruction did not release the thread-local view gate");
}
struct ProducerView {
  WindowsMaintenancePresentation* presentation = nullptr;
  std::exception_ptr error;
};
LRESULT CALLBACK ProducerProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* view = reinterpret_cast<ProducerView*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    view = static_cast<ProducerView*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(view));
  }
  try {
    LRESULT result = 0;
    if (view && view->presentation->HandleMessage(window, message, wparam, lparam, result))
      return result;
  } catch (...) {
    if (view)
      view->error = std::current_exception();
  }
  if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
  if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
  return DefWindowProcW(window, message, wparam, lparam);
}
void ProducerPresentationFixture() {
  WindowsMaintenancePresentation presentation(FixtureGame(), "repair");
  Require(!presentation.Existing(), "producer unexpectedly reused a prior view");
  ProducerView view{&presentation};
  WNDCLASSW type{};
  type.lpfnWndProc = ProducerProcedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"STFCFixtureProducerRepairV1";
  Require(RegisterClassW(&type), "producer fixture class registration failed");
  const auto window = CreateWindowExW(WS_EX_APPWINDOW, type.lpszClassName, L"Arbitrary producer caption",
                                       WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                       100, 100, 500, 350, nullptr, nullptr, type.hInstance, &view);
  Require(window, "producer fixture window creation failed");
  presentation.Attach(window, {}, [&] {
    Require(GetCurrentThreadId() == ui_thread && IsWindowVisible(window) && !IsIconic(window),
            "producer reported visibility on the wrong thread or while hidden");
    ++presentations;
  });
  Require(presentation.Present() && presentations == 1, "producer initial presentation failed");
  auto controller = std::async(std::launch::async, [&] {
    try {
      ShowWindow(window, SW_HIDE);
      Require(!ShowExistingWindowsMaintenance(FixtureGame(), GetCurrentProcessId(), Started()),
              "sessions alias selected a repair producer");
      ExternalReveal(Started(), FixtureGame().c_str(), false, L"sessions");
      ExternalReveal(Started() + 1, FixtureGame().c_str(), false, L"repair");
      ExternalReveal(Started(), OtherFixtureGame().c_str(), false, L"repair");
      Require(!IsWindowVisible(window), "producer mismatch changed visibility");
      ExternalReveal(Started(), FixtureGame().c_str(), true, L"repair");
      ShowWindow(window, SW_MINIMIZE);
      Require(ShowExistingWindowsMaintenanceView(FixtureGame(), "repair", GetCurrentProcessId(), Started()) &&
                  !IsIconic(window), "producer minimized window was not restored");
      SetWindowPos(window, nullptr, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      Require(ShowExistingWindowsMaintenanceView(FixtureGame(), "repair"), "producer off-screen reveal failed");
      MONITORINFO monitor{sizeof(monitor)};
      RECT rectangle{};
      Require(GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
                  GetWindowRect(window, &rectangle) && rectangle.left >= monitor.rcWork.left &&
                  rectangle.top >= monitor.rcWork.top && rectangle.right <= monitor.rcWork.right &&
                  rectangle.bottom <= monitor.rcWork.bottom, "producer default fit left the window off-screen");
      WindowsMaintenancePresentation duplicate(FixtureGame(), "repair");
      Require(duplicate.Existing(), "producer duplicate did not reuse its existing view");
      WindowsMaintenancePresentation sessions_view(FixtureGame(), "sessions");
      Require(!sessions_view.Existing(), "distinct producer/session kinds shared a creation gate");
      Require(!ShowExistingWindowsMaintenanceView(FixtureGame(), "bad kind") &&
                  !ShowExistingWindowsMaintenanceView(FixtureGame(), std::string(32, 'a')) && presentations == 1,
              "invalid producer kind was accepted or reveal repeated presentation notification");
    } catch (...) {
      PostMessageW(window, WM_CLOSE, 0, 0);
      throw;
    }
    PostMessageW(window, WM_CLOSE, 0, 0);
  });
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  controller.get();
  if (view.error)
    std::rethrow_exception(view.error);
  Require(!ShowExistingWindowsMaintenanceView(FixtureGame(), "repair"), "destroyed producer endpoint remained active");
}
} // namespace

namespace stfc::profiles {
std::filesystem::path DefaultCatalogRoot() { return L"C:/fixture/catalog"; }
struct InstallationLease::Impl { std::string identity; };
InstallationLease::InstallationLease(const std::filesystem::path&, const std::filesystem::path& game, bool, bool,
                                     std::string_view)
    : impl_(std::make_unique<Impl>()) {
  impl_->identity = std::string(64, game.filename() == L"other-game" ? 'b' : 'a');
}
InstallationLease::~InstallationLease() = default;
const std::string& InstallationLease::PhysicalIdentity() const { return impl_->identity; }
struct MaintenanceCoordinator::Impl {
  MaintenancePlan plan;
  bool reserved = false;
};
MaintenanceCoordinator::MaintenanceCoordinator(const std::filesystem::path&, const std::filesystem::path& game)
    : impl_(std::make_unique<Impl>()) {
  Worker();
  impl_->plan.game_directory = game;
  impl_->plan.physical_identity = "fixture-installation";
  inspected = true;
  Wait([] { return allow_inspection.load(); });
  const auto inspection = ++inspections;
  if (fixture_mode == "ordinary-inspection-failure" && inspection == 1)
    throw CatalogError("synthetic_inspection", "Synthetic inspection failure");
  const auto count = fixture_mode.starts_with("ordinary-") ? (fixture_mode == "ordinary-extra-review" ? 2u : 1u)
                   : fixture_mode == "oversized-plan" ? 96u
                   : fixture_mode == "layout-stability" ? 34u : 13u;
  for (std::uint32_t index = 0; index != count; ++index) {
    MaintenanceSession session;
    session.process_id = 100 + index;
    session.started = 1000 + index;
    session.executable = game / "prime.exe";
    session.working_directory = game;
    session.label = index ? "Profile " + std::to_string(index) : "Ordinary login";
    if (index || fixture_mode == "ordinary-named-review") {
      constexpr char hex[] = "0123456789abcdef";
      session.profile_id = std::string(30, '0') + hex[index / 16] + hex[index % 16];
    }
    if (index == 1 && fixture_mode == "layout-stability") {
      session.label.clear();
      for (int i = 0; i != 40; ++i)
        session.label += "\xe6\x98\x9f";
    }
    if (fixture_mode == "oversized-plan") {
      session.profile_id.clear();
      session.label = "Ordinary login";
      session.arguments = {"-ccm", std::string(4096, '\\'), "-logFile", std::string(4096, '\\')};
    }
    if (fixture_mode == "ordinary-route-review") {
      session.phase = "needs-attention";
      session.message = "Synthetic unverified route";
    }
    impl_->plan.sessions.push_back(std::move(session));
  }
}
MaintenanceCoordinator::~MaintenanceCoordinator() = default;
const MaintenancePlan& MaintenanceCoordinator::Plan() const noexcept { return impl_->plan; }
std::string MaintenanceCoordinator::ExportPlan() const { return detail::EncodeMaintenancePlan(impl_->plan).dump(); }
void MaintenanceCoordinator::ImportPlan(std::string_view serialized) {
  Worker();
  impl_->plan.message = nlohmann::json::parse(serialized).at("message").get<std::string>();
}
void MaintenanceCoordinator::Refresh() {
  Worker();
  ++refreshes;
}
void MaintenanceCoordinator::SetReopen(bool reopen) {
  Worker();
  for (auto& session : impl_->plan.sessions)
    session.reopen = reopen;
}
void MaintenanceCoordinator::SelectStoppedForReopen() {
  Worker();
  for (auto& session : impl_->plan.sessions)
    if (session.phase == "stopped")
      session.reopen = true;
}
void MaintenanceCoordinator::Reserve() {
  Worker();
  Require(!impl_->reserved, "view reserved twice");
  ++reserve_attempts;
  if (fixture_mode == "ordinary-reserve-race")
    throw CatalogError("sessions_changed", "Synthetic session set changed. Refresh before confirming.");
  if (fixture_mode == "oversized-plan")
    detail::CheckMaintenanceIntentCapacity(impl_->plan);
  impl_->reserved = true;
  ++reservations;
}
void MaintenanceCoordinator::Release() {
  Worker();
  Require(impl_->reserved, "view released without an owned operation");
  impl_->reserved = false;
  ++releases;
}
void MaintenanceCoordinator::Close(const MaintenanceProgress& report, const std::atomic_bool*, std::chrono::seconds) {
  Worker();
  ++closes;
  Require(accepted == 1, "session close happened before producer acceptance");
  impl_->plan.phase = "closing";
  for (auto& session : impl_->plan.sessions) {
    if (fixture_mode == "partial-close-failure" && session.process_id == 103) {
      session.phase = "close-failed";
      throw std::runtime_error("Synthetic close timeout");
    }
    session.phase = "stopped";
    if (fixture_mode == "layout-stability" && session.process_id == 100)
      impl_->plan.message = LongError();
    if (report)
      report(impl_->plan);
    if (fixture_mode == "layout-stability" && session.process_id == 100) {
      progress_waiting = true;
      Wait([] { return allow_progress.load(); });
    }
  }
}
void MaintenanceCoordinator::WithStoppedInstallation(const std::function<void(const InstallationLease&)>& action,
                                                     const MaintenanceProgress& report) {
  Worker();
  for (const auto& session : impl_->plan.sessions)
    Require(session.phase == "stopped", "apply preceded complete close");
  impl_->plan.phase = "applying";
  if (report)
    report(impl_->plan);
  InstallationLease lease({}, {}, true);
  action(lease);
}
void MaintenanceCoordinator::Restart(const MaintenanceProgress& report, bool failed_only) {
  Worker();
  impl_->plan.phase = "restarting";
  if (failed_only)
    ++retries;
  for (auto& session : impl_->plan.sessions) {
    if (!session.reopen)
      continue;
    if (failed_only && session.phase != "restart-failed")
      continue;
    if (!failed_only && session.phase != "stopped" && session.phase != "restart-failed")
      continue;
    if (!failed_only && session.process_id == 105) {
      session.phase = "restart-failed";
      session.message = "Synthetic launch failure";
    } else {
      session.phase = "restarted";
      session.message.clear();
      session.restarted_process_id = 1000 + session.process_id;
      ++starts;
    }
    if (report)
      report(impl_->plan);
  }
  impl_->plan.phase = failed_only ? "complete" : "restart-failed";
  if (fixture_mode == "continuation-loss") {
    // A final response was lost after progress reported live children. The view
    // must preserve that progress and never retry from the owner's stale plan.
    for (auto& session : impl_->plan.sessions)
      session.phase = "stopped";
  }
}
} // namespace stfc::profiles

int main(int argc, char** argv) try {
  if (argc == 6 && std::string_view(argv[1]) == "--reveal-fixture") {
    const auto game = std::filesystem::path(argv[4]);
    const auto pid = std::stoul(argv[2]);
    const auto started = std::stoull(argv[3]);
    const bool shown = std::string_view(argv[5]) == "sessions"
                           ? ShowExistingWindowsMaintenance(game, pid, started)
                           : ShowExistingWindowsMaintenanceView(game, argv[5], pid, started);
    return shown ? 0 : 1;
  }
  const std::string mode = argc == 2 ? argv[1] : "update-retry";
  if (mode == "hidden-startup") {
    Require(FixtureChild(L"recover-window", true) == 0, "inherited SW_HIDE recovery fixture failed");
    std::cout << "Native maintenance view passed: " << mode << '\n';
    return 0;
  }
  if (mode == "layout-stability")
    MaintenanceWorkAreaMatrix();
  fixture_mode = mode;
  ui_thread = GetCurrentThreadId();
  if (mode == "producer-presentation") {
    ProducerPresentationFixture();
    std::cout << "Native maintenance view passed: " << mode << '\n';
    return 0;
  }
  WindowsMaintenanceOptions options;
  const bool ordinary_fixture = mode.starts_with("ordinary-");
  const auto fixture_count = ordinary_fixture ? (mode == "ordinary-extra-review" ? 2u : 1u)
                           : mode == "layout-stability" ? 34u : 13u;
  options.update = mode != "restart-preview" && mode != "ordinary-explicit-review";
  options.target_label = "fixture";
  options.reopen_available = mode != "no-reopen-unavailable" && mode != "ordinary-no-reopen";
  options.presented = [&] {
    Require(GetCurrentThreadId() == ui_thread.load(), "presentation callback ran off the UI thread");
    const auto window = FixtureWindow();
    Require(window && IsWindowVisible(window) && !IsIconic(window), "presentation was reported for an invisible view");
    ++presentations;
  };
  if (ordinary_fixture && mode != "ordinary-explicit-review")
    options.confirmed_ordinary_update = WindowsMaintenanceInitiatingSession{
        mode == "ordinary-pid-review" ? 101u : 100u, mode == "ordinary-created-review" ? 1001u : 1000u};
  options.accepted = [&](const MaintenancePlan& plan, bool reopen) {
    Worker();
    Require(plan.sessions.size() == fixture_count &&
                reopen == (!mode.starts_with("no-reopen") && mode != "ordinary-no-reopen"),
            "acceptance did not receive captured mixed session plan");
    ++accepted;
    if (mode == "acceptance-failure" || mode == "ordinary-acceptance-failure")
      throw std::runtime_error("Synthetic handoff refusal");
    if (mode == "long-error")
      throw std::runtime_error(LongError());
  };
  options.apply = [&](const InstallationLease&) {
    Worker();
    ++applies;
    if (mode == "no-reopen-apply-failure" || mode == "ordinary-apply-failure")
      throw std::runtime_error("Synthetic apply refusal");
  };
  options.after_apply = [&](MaintenanceCoordinator& coordinator, const MaintenanceProgress& report) {
    Worker();
    ++finalized;
    if (!options.reopen_available) {
      auto plan = nlohmann::json::parse(coordinator.ExportPlan());
      plan["message"] = "The update is installed. Start the game normally to reopen sessions.";
      coordinator.ImportPlan(plan.dump());
      report(coordinator.Plan());
    }
  };
  options.restart = [&](MaintenanceCoordinator& coordinator, const MaintenanceProgress& report, bool failed_only) {
    Worker();
    coordinator.Restart(report, failed_only);
    if (mode == "continuation-loss")
      throw CatalogError("maintenance_continuation_lost", "Synthetic continuation loss");
  };
  if (mode == "ordinary-invalid-options") {
    options.accepted = {};
    try {
      (void)ShowWindowsMaintenance(L"C:/fixture/catalog", FixtureGame(), options);
      throw std::runtime_error("ordinary update accepted missing producer consent callback");
    } catch (const std::invalid_argument&) {
      Require(!inspected && !accepted && !closes && !applies, "invalid ordinary option started work");
      std::cout << "Native maintenance view passed: " << mode << '\n';
      return 0;
    }
  }
  if (mode == "view-gate-contended") {
    ContendedViewGate(options);
    std::cout << "Native maintenance view passed: " << mode << '\n';
    return 0;
  }
  if (mode == "view-gate-reentrant") {
    SameThreadViewGate();
    std::cout << "Native maintenance view passed: " << mode << '\n';
    return 0;
  }
  auto controller = std::async(std::launch::async, [&] {
    HWND window = nullptr;
    try {
      Wait([&] {
        window = FixtureWindow();
        return window && GetDlgItem(window, 206);
      });
      const auto action = GetDlgItem(window, 206);
      Wait([] { return inspected.load(); });
      if (ordinary_fixture) {
        Require((IsWindowVisible(window) != FALSE) == (mode == "ordinary-explicit-review"),
                "ordinary inspection did not preserve its initial presentation contract");
        allow_inspection = true;
        if (mode == "ordinary-auto") {
          Wait([&] { return !IsWindow(window); }, "successful ordinary update did not close its progress window");
          return;
        }
        const bool automatic_failure = mode == "ordinary-reserve-race" || mode == "ordinary-apply-failure" ||
                                       mode == "ordinary-acceptance-failure";
        const auto status = GetDlgItem(window, 203);
        Wait([&] {
          return IsWindowVisible(window) && IsWindowEnabled(GetDlgItem(window, 207)) &&
                 (automatic_failure || IsWindowEnabled(GetDlgItem(window, 208))) &&
                 (!automatic_failure || Text(status).find(L"Synthetic") != std::wstring::npos);
        }, "ordinary fallback or failure was not presented");
        if (mode == "ordinary-apply-failure" || mode == "ordinary-acceptance-failure") {
          Require(accepted == 1 && reserve_attempts == 1 && applies == (mode == "ordinary-apply-failure" ? 1 : 0),
                  "ordinary failure repeated or skipped its producer handoff");
          Require(!starts && !retries, "ordinary failure restarted without explicit recovery");
          Require(closes == (mode == "ordinary-apply-failure" ? 1 : 0),
                  "ordinary close preceded successful producer acceptance");
        } else {
          Require(!accepted && !closes && !applies && !starts, "ordinary fallback performed maintenance");
          const auto attempts = mode == "ordinary-reserve-race" ? 1 : 0;
          Require(reserve_attempts == attempts && !reservations, "ordinary fallback claimed a reservation");
          const auto before = inspections.load() + refreshes.load();
          SendMessageW(GetDlgItem(window, 208), BM_CLICK, 0, 0);
          Wait([&] {
            return inspections.load() + refreshes.load() > before && IsWindowEnabled(GetDlgItem(window, 208));
          });
          Require(!accepted && !closes && !applies && reserve_attempts == attempts,
                  "refresh silently resubmitted a previously attempted or declined ordinary update");
          Require(IsWindowVisible(window), "refresh hid the explicit session review");
          if (mode == "ordinary-no-reopen") {
            const auto reopen = GetDlgItem(window, 205);
            Require(!IsWindowEnabled(reopen) && SendMessageW(reopen, BM_GETCHECK, 0, 0) == BST_UNCHECKED &&
                        Text(status).find(L"start the game normally") != std::wstring::npos &&
                        IsWindowEnabled(action) && Text(action) == L"Close sessions and update",
                    "ordinary manual-start target skipped its visible warning or explicit confirmation");
            SendMessageW(action, BM_CLICK, 0, 0);
            Wait([&] {
              return IsWindowEnabled(GetDlgItem(window, 207)) &&
                     Text(status).find(L"The update is installed") != std::wstring::npos;
            });
            Require(IsWindowVisible(window) && accepted == 1 && applies == 1 && finalized == 1 && !starts,
                    "explicit manual-start completion closed its results or reopened the game");
          }
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
        Wait([&] { return !IsWindow(window); });
        return;
      }
      Require(IsWindowVisible(window), "session review is hidden");
      const auto geometry = Bounds(window);
      Require(!(GetWindowLongPtrW(window, GWL_STYLE) & (WS_THICKFRAME | WS_MAXIMIZEBOX)),
              "session window can resize independently of its fixed layout");
      Require(!IsWindowEnabled(action), "loading preview was prematurely confirmable");
      allow_inspection = true;
      const auto count = mode == "oversized-plan" ? 96 : mode == "layout-stability" ? 34 : 13;
      const auto action_label = !options.reopen_available ? std::wstring{L"Close sessions and update"}
                                : options.update ? L"Update and restart " + std::to_wstring(count)
                                               : L"Restart " + std::to_wstring(count) + L" sessions";
      Wait([&] { return IsWindowEnabled(action) && Text(action) == action_label; });
      if (mode == "recover-window") {
        Require(presentations == 1, "initial visible presentation was not reported once");
        const auto list = GetDlgItem(window, 201);
        LVITEMW selected{};
        selected.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        selected.state = selected.stateMask;
        SendMessageW(list, LVM_SETITEMSTATE, 10, reinterpret_cast<LPARAM>(&selected));
        SendMessageW(list, LVM_ENSUREVISIBLE, 12, FALSE);
        const auto top = SendMessageW(list, LVM_GETTOPINDEX, 0, 0);
        ShowWindow(window, SW_HIDE);
        Require(!IsWindowVisible(window), "fixture could not hide review");
        Require(!ShowExistingWindowsMaintenance(OtherFixtureGame(), GetCurrentProcessId(), Started()) &&
                    !ShowExistingWindowsMaintenance(FixtureGame(), GetCurrentProcessId(), Started() + 1) &&
                    !ShowExistingWindowsMaintenance(FixtureGame(), GetCurrentProcessId() + 1, Started()) &&
                    !ShowExistingWindowsMaintenance(FixtureGame(), GetCurrentProcessId(), 0) &&
                    !ShowExistingWindowsMaintenance(L"relative/game"),
                "reveal accepted an unrelated installation or stale/incomplete process identity");
        Require(!IsWindowVisible(window), "mismatched reveal changed visibility");
        ExternalReveal(Started() + 1, FixtureGame().c_str(), false);
        ExternalReveal(Started(), OtherFixtureGame().c_str(), false);
        Require(!IsWindowVisible(window), "external mismatch revealed another installation/process");
        ExternalReveal(Started(), FixtureGame().c_str(), true);
        Require(IsWindowVisible(window) && !IsIconic(window), "external reveal did not show review");
        Unshifted(window, geometry, "hidden window recovery");
        ShowWindow(window, SW_MINIMIZE);
        Require(IsIconic(window), "fixture could not minimize review");
        Require(ShowExistingWindowsMaintenance(FixtureGame(), GetCurrentProcessId(), Started()),
                "minimized review did not acknowledge reveal");
        Require(!IsIconic(window) && IsWindowVisible(window), "minimized review was not restored");
        SetWindowPos(window, nullptr, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        Require(ShowExistingWindowsMaintenance(FixtureGame()), "off-screen review could not be revealed");
        FitsCurrentWorkArea(window, {201, 202, 203, 204, 205, 206, 207, 208, 209, 210});
        const auto observations = inspections.load() + refreshes.load();
        const auto duplicate = ShowWindowsMaintenance(L"C:/fixture/catalog", FixtureGame(), options);
        Require(duplicate.existing && !duplicate.accepted && !duplicate.applied && !duplicate.completed,
                "opening the same view did not report reveal-only reuse");
        Require(inspections + refreshes == observations && presentations == 1 && !accepted && !applies &&
                    !closes && !starts && !reservations,
                "reveal/reuse performed or repeated maintenance callbacks");
        Require(SendMessageW(list, LVM_GETNEXTITEM, -1, LVNI_SELECTED) == 10 &&
                    SendMessageW(list, LVM_GETTOPINDEX, 0, 0) == top,
                "reveal/reuse changed session selection or scroll position");
        PostMessageW(window, WM_CLOSE, 0, 0);
        Wait([&] { return !IsWindow(window); });
        return;
      }
      Unshifted(window, geometry, "loaded");
      Require(SendMessageW(GetDlgItem(window, 201), LVM_GETITEMCOUNT, 0, 0) == count,
              "list did not display the captured sessions");
      Require(Text(GetDlgItem(window, 202))
                      .find(mode == "oversized-plan"     ? L"0 profiles + 96 ordinary"
                            : mode == "layout-stability" ? L"33 profiles + 1 ordinary"
                                                         : L"12 profiles + 1 ordinary") != std::wstring::npos,
              "summary did not include the ordinary session");
      Require(Text(action) == action_label, "confirmation did not disclose total affected sessions");
      CopyableInstallationFooter(window);
      Unshifted(window, geometry, "copyable installation footer");
      const auto reopen = GetDlgItem(window, 205);
      Require((GetWindowLongPtrW(reopen, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX &&
                  SendMessageW(reopen, BM_GETCHECK, 0, 0) ==
                      (options.reopen_available ? BST_CHECKED : BST_UNCHECKED),
              "styled reopening control lost its native auto-checkbox type or initial checked state");
      if (!options.reopen_available) {
        Require(!IsWindowEnabled(reopen) && Text(reopen) == L"Reopen unavailable for this version",
                "unsupported reopening remained selectable");
        Require(Text(GetDlgItem(window, 203)).find(L"start the game normally") != std::wstring::npos,
                "install-only preview omitted normal-start guidance");
        Unshifted(window, geometry, "unsupported reopen preview");
      }
      if (mode == "restart-preview") {
        Require(!IsWindowEnabled(reopen) && Text(reopen) == L"Reopen these running sessions" &&
                    Text(window) == L"Restart STFC sessions",
                "restart-only preview did not disclose its fixed checked reopening choice");
        FitsCurrentWorkArea(window, {201, 202, 203, 204, 205, 206, 207, 208, 209, 210});
        PresentationEventsStayFixed(window, geometry);
        Require(!IsWindowEnabled(reopen) && SendMessageW(reopen, BM_GETCHECK, 0, 0) == BST_CHECKED &&
                    (GetWindowLongPtrW(reopen, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX,
                "presentation notifications changed the disabled native restart-only checkbox");
      }
      if (mode == "layout-stability") {
        FitsCurrentWorkArea(window, {201, 202, 203, 204, 205, 206, 207, 208, 209, 210});
        PresentationEventsStayFixed(window, geometry);
        SameDpiMonitorMoves(window, geometry);
        RejectedDpiKeepsPresentation(window, geometry);
        SendMessageW(GetDlgItem(window, 208), BM_CLICK, 0, 0);
        Wait(
            [&] {
              return refreshes == 1 && IsWindowEnabled(action) &&
                     Text(GetDlgItem(window, 203)).find(L"Only the listed running sessions") != std::wstring::npos;
            },
            "session preview did not recover through Refresh after a rejected DPI transition");
        Require(accepted == 0 && applies == 0 && starts == 0, "presentation recovery started a session operation");
        Unshifted(window, geometry, "Refresh after rejected DPI");
        FixedHeaderGestures(window, geometry);
        Require(IsWindowEnabled(reopen), "update preview did not permit choosing whether to reopen");
        Focus(reopen);
        for (const bool checked : {false, true}) {
          PostMessageW(reopen, WM_KEYDOWN, VK_SPACE, 0);
          PostMessageW(reopen, WM_KEYUP, VK_SPACE, static_cast<LPARAM>(0xc0000001));
          const auto expected_label = checked ? action_label : L"Close sessions and update";
          Wait(
              [&] {
                return SendMessageW(reopen, BM_GETCHECK, 0, 0) == (checked ? BST_CHECKED : BST_UNCHECKED) &&
                       Text(action) == expected_label;
              },
              "native checkbox Space did not update the reopening choice");
          Require((GetWindowLongPtrW(reopen, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX,
                  "native Space changed the reopening checkbox type");
          Unshifted(window, geometry, "native checkbox Space");
        }
      }
      Capture(window);
      if (mode == "cancel" || mode == "restart-preview") {
        const auto cancel = GetDlgItem(window, 207);
        Focus(cancel);
        Require((GetWindowLongPtrW(cancel, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
                "cancel button lost its owner-drawn style after keyboard focus");
        PostMessageW(cancel, WM_KEYDOWN, VK_SPACE, 0);
        PostMessageW(cancel, WM_KEYUP, VK_SPACE, static_cast<LPARAM>(0xc0000001));
        Wait([&] { return !IsWindow(window); });
        return;
      }
      if (mode.starts_with("no-reopen")) {
        SendMessageW(GetDlgItem(window, 205), BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(window, WM_COMMAND, 205, reinterpret_cast<LPARAM>(GetDlgItem(window, 205)));
        Require(Text(action) == L"Close sessions and update", "unchecked reopen kept a restart promise");
        Unshifted(window, geometry);
      }
      if (!options.reopen_available)
        SendMessageW(reopen, BM_SETCHECK, BST_CHECKED, 0); // A forged control state cannot request reopening.
      Focus(GetDlgItem(window, 201));
      TabTo(window, action);
      Require((GetWindowLongPtrW(action, GWL_STYLE) & BS_TYPEMASK) == BS_OWNERDRAW,
              "native Tab navigation converted the owner-drawn primary button style");
      PostMessageW(action, WM_KEYDOWN, VK_RETURN, 0);
      if (mode == "layout-stability") {
        Wait([&] {
          return progress_waiting.load() &&
                 Text(GetDlgItem(window, 203)).find(L"Long fixture error") != std::wstring::npos;
        });
        Unshifted(window, geometry);
        const auto list = GetDlgItem(window, 201);
        LVITEMW selected{};
        selected.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        selected.state = selected.stateMask;
        SendMessageW(list, LVM_SETITEMSTATE, 30, reinterpret_cast<LPARAM>(&selected));
        SendMessageW(list, LVM_ENSUREVISIBLE, 32, FALSE);
        const auto top = SendMessageW(list, LVM_GETTOPINDEX, 0, 0);
        Require(top > 0, "many-session fixture did not exercise scrolling");
        const auto status_style = GetWindowLongPtrW(GetDlgItem(window, 203), GWL_STYLE);
        Require((status_style & ES_READONLY) && (status_style & ES_MULTILINE) && (status_style & WS_VSCROLL),
                "long status is not in a fixed scrollable read-only multiline control");
        Require(Text(GetDlgItem(window, 203)).size() > 1000, "long diagnostic was truncated in the text control");
        allow_progress = true;
        Wait([&] { return IsWindowEnabled(action) && Text(action) == L"Retry failed sessions"; });
        Unshifted(window, geometry);
        Require(SendMessageW(list, LVM_GETNEXTITEM, -1, LVNI_SELECTED) == 30, "progress lost session selection");
        Require(SendMessageW(list, LVM_GETTOPINDEX, 0, 0) == top, "progress shifted the session scroll position");
        Require(starts == 33, "many-session restart did not preserve successful rows");
        SendMessageW(action, BM_CLICK, 0, 0);
        Wait([&] { return IsWindowEnabled(GetDlgItem(window, 207)) && starts == 34; });
        Unshifted(window, geometry);
        Require(SendMessageW(list, LVM_GETNEXTITEM, -1, LVNI_SELECTED) == 30 &&
                    SendMessageW(list, LVM_GETTOPINDEX, 0, 0) == top,
                "completion shifted session navigation");
      } else if (mode == "oversized-plan") {
        Wait([&] {
          return IsWindowEnabled(GetDlgItem(window, 207)) &&
                 Text(GetDlgItem(window, 203)).find(L"too large") != std::wstring::npos;
        });
        Require(accepted == 0 && closes == 0 && applies == 0 && starts == 0 && reservations == 0,
                "oversized intent reached a destructive callback");
      } else if (mode == "acceptance-failure") {
        Wait([&] {
          return Text(GetDlgItem(window, 204)).empty() &&
                 Text(GetDlgItem(window, 203)).find(L"Synthetic handoff refusal") != std::wstring::npos;
        });
        Require(!IsWindowEnabled(action), "failed acceptance allowed another authenticated handoff");
        Require(applies == 0 && starts == 0, "failed acceptance continued operation");
      } else if (mode == "long-error") {
        Wait([&] {
          return IsWindowEnabled(GetDlgItem(window, 207)) &&
                 Text(GetDlgItem(window, 203)).find(L"Long fixture error") != std::wstring::npos;
        });
        Require(!IsWindowEnabled(action) && applies == 0 && starts == 0,
                "long acceptance error continued the operation");
        Require(Text(GetDlgItem(window, 203)).size() > 1000, "long error was not retained for reading");
        ScrollableDiagnostic(GetDlgItem(window, 203));
        Capture(window, L"STFC_UI_FIXTURE_DIAGNOSTIC_CAPTURE");
      } else if (mode == "continuation-loss") {
        Wait([&] {
          return IsWindowEnabled(GetDlgItem(window, 207)) &&
                 Text(GetDlgItem(window, 203)).find(L"Synthetic continuation loss") != std::wstring::npos;
        });
        Require(!IsWindowEnabled(action), "lost continuation offered stale-plan retry");
        Require(starts == 12 && retries == 0 && applies == 1, "lost continuation retried launches");
      } else if (mode == "no-reopen-apply-failure") {
        Wait([&] { return IsWindowEnabled(action) && Text(action) == L"Reopen stopped sessions"; });
        Require(starts == 0 && applies == 1 && finalized == 0, "failed update changed reopen selection implicitly");
        SendMessageW(action, BM_CLICK, 0, 0);
        Wait([&] { return IsWindowEnabled(action) && Text(action) == L"Retry failed sessions"; });
        Require(starts == 12, "explicit recovery did not reopen stopped sessions after the prior no-reopen choice");
        SendMessageW(action, BM_CLICK, 0, 0);
        Wait([&] { return IsWindowEnabled(GetDlgItem(window, 207)) && starts == 13; });
        Require(applies == 1 && finalized == 0 && retries == 1, "recovery repeated a refused update");
        Require(Text(GetDlgItem(window, 203)).find(L"not installed") != std::wstring::npos,
                "recovery claimed the refused update was installed");
      } else if (mode == "no-reopen" || mode == "no-reopen-unavailable") {
        Wait([&] { return IsWindowEnabled(GetDlgItem(window, 207)) && Text(GetDlgItem(window, 207)) == L"Close"; });
        Require(applies == 1 && finalized == 1 && starts == 0,
                "unchecked reopen suppressed finalization or launched games");
        if (!options.reopen_available)
          Require(Text(GetDlgItem(window, 203)).find(L"Start the game normally") != std::wstring::npos,
                  "installed result omitted normal-start guidance");
      } else if (mode == "partial-close-failure") {
        Wait([&] { return IsWindowEnabled(action) && Text(action) == L"Reopen stopped sessions"; });
        Require(applies == 0, "failed close still applied the update");
        SendMessageW(action, BM_CLICK, 0, 0);
        Wait([&] { return IsWindowEnabled(GetDlgItem(window, 207)) && starts == 3; });
        Require(applies == 0 && finalized == 0 && starts == 3, "restore did not preserve still-running originals");
        Require(Text(GetDlgItem(window, 203)).find(L"not installed") != std::wstring::npos,
                "restore claimed an unapplied update was installed");
      } else {
        Wait([&] { return IsWindowEnabled(action) && Text(action) == L"Retry failed sessions"; });
        Require(starts == 12 && applies == 1 && finalized == 1, "first pass did not keep twelve successful launches");
        SendMessageW(action, BM_CLICK, 0, 0);
        Wait([&] {
          return Text(GetDlgItem(window, 207)) == L"Close" && IsWindowEnabled(GetDlgItem(window, 207)) && starts == 13;
        });
        Require(retries == 1 && applies == 1 && finalized == 1 && reservations == 1,
                "retry repeated install, finalization or reservation");
        Require(!IsWindowEnabled(action), "completed retry remained launchable");
      }
      Unshifted(window, geometry);
      SendMessageW(GetDlgItem(window, 207), BM_CLICK, 0, 0);
    } catch (...) {
      allow_inspection = true;
      allow_progress = true;
      if (window && IsWindow(window)) {
        try {
          Wait([&] { return !IsWindow(window) || IsWindowEnabled(GetDlgItem(window, 207)); });
        } catch (...) {
        }
        PostMessageW(window, WM_CLOSE, 0, 0);
      }
      throw;
    }
  });
  const auto result = ShowWindowsMaintenance(L"C:/fixture/catalog", FixtureGame(), options);
  controller.get();
  if (ordinary_fixture) {
    if (mode == "ordinary-auto" || mode == "ordinary-no-reopen")
      Require(result.accepted && result.applied && result.completed && result.error.empty() && accepted == 1 &&
                  reserve_attempts == 1 && reservations == 1 && closes == 1 && applies == 1 && finalized == 1 &&
                  starts == (mode == "ordinary-auto" ? 1 : 0),
              "ordinary update did not complete once through the shared operation path");
    else if (mode == "ordinary-apply-failure" || mode == "ordinary-acceptance-failure")
      Require(result.accepted && !result.applied && !result.completed && !result.error.empty() && !starts,
              "failed ordinary update was reported as a clean success");
    else
      Require(!result.accepted && !result.applied && !result.completed && !accepted && !closes && !applies && !starts,
              "ordinary review fallback changed maintenance state");
  } else if (mode == "cancel" || mode == "restart-preview" || mode == "recover-window")
    Require(!result.accepted && !result.completed && !result.applied && reservations == 0 && applies == 0 &&
                accepted == 0 && starts == 0,
            "cancelling preview mutated maintenance state");
  else if (mode == "oversized-plan")
    Require(!result.accepted && !result.completed && !result.error.empty(),
            "oversized intent was not refused before acceptance");
  else if (mode == "acceptance-failure" || mode == "long-error")
    Require(result.accepted && !result.completed && !result.error.empty(), "handoff refusal was not reported");
  else if (mode == "partial-close-failure" || mode == "no-reopen-apply-failure")
    Require(result.accepted && !result.applied && result.completed,
            "partial close restoration was not reported separately from apply");
  else if (mode == "continuation-loss")
    Require(result.accepted && result.applied && !result.completed && result.plan.sessions[0].phase == "restarted",
            "lost continuation did not retain last reported progress");
  else
    Require(result.accepted && result.applied && result.completed && result.error.empty(),
            "successful retry did not complete");
  Require(releases == (result.completed ? 1 : 0), "view retained a successful reservation or released failed work");
  std::cout << "Native maintenance view passed: " << mode << '\n';
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
