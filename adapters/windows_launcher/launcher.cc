// Native presentation only. Catalog, launch dispatch and status belong to the shared core.
#include "stfc_profiles/windows_launcher.h"
#include "stfc_profiles/catalog.h"
#include <Windows.h>
#include <shobjidl.h>
#include <nlohmann/json.hpp>
#include <array>
#include <exception>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace stfc::profiles {
namespace {
using Json = nlohmann::json;
constexpr UINT completed = WM_APP + 41;
enum Control { profiles = 101, name, play, create, rename, refresh, status };
std::wstring Wide(std::string_view value) {
  if (value.empty()) return {};
  const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (!size) throw std::runtime_error("Profile text is not valid UTF-8.");
  std::wstring result(size, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size);
  return result;
}
std::string Utf8(std::wstring_view value) {
  if (value.empty()) return {};
  const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
  if (!size) throw std::runtime_error("Profile text could not be read.");
  std::string result(size, '\0');
  WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
  return result;
}
std::string PathText(const std::filesystem::path& path) {
  const auto text = path.u8string(); return {text.begin(), text.end()};
}
Json Call(Json request) {
  request["apiVersion"] = 2;
  auto result = Json::parse(ExecuteCatalogRequest(request.dump()));
  if (!result.value("ok", false)) throw std::runtime_error(result.at("error").at("message").get<std::string>());
  return result;
}
struct Window {
  std::filesystem::path game;
  std::function<std::unique_ptr<LauncherAdmission>()> admit;
  Json entries = Json::array(), reply;
  std::string error, selection, completed_selection;
  std::thread worker;
  bool busy = false;
};
void Text(HWND window, const std::wstring& text) { SetDlgItemTextW(window, status, text.c_str()); }
void Enable(HWND window, bool enabled) {
  for (const int id : {profiles, name, play, create, rename, refresh}) EnableWindow(GetDlgItem(window, id), enabled);
}
void Select(HWND window, Window& state) {
  const auto selected = SendDlgItemMessageW(window, profiles, CB_GETCURSEL, 0, 0);
  if (selected == CB_ERR || static_cast<std::size_t>(selected) >= state.entries.size()) return;
  const auto& entry = state.entries[static_cast<std::size_t>(selected)];
  state.selection = entry.at("id").get<std::string>();
  SetDlgItemTextW(window, name, Wide(entry.at("name").get<std::string>()).c_str());
  const auto activity = entry.value("activity", std::string{"unavailable"});
  EnableWindow(GetDlgItem(window, play), activity == "stopped" || activity == "ordinary");
  Text(window, entry.at("kind") == "windows-user"
      ? L"Uses your existing Windows login and normal game settings."
      : activity == "running" ? L"This profile is already running."
      : activity == "unavailable" ? L"This profile needs attention. Refresh before launching."
      : L"Uses this profile's saved login, settings and sign-in browser. A new profile starts at sign-in.");
}
void Populate(HWND window, Window& state) {
  state.entries = state.reply.at("profiles");
  SendDlgItemMessageW(window, profiles, CB_RESETCONTENT, 0, 0);
  int selected = 0;
  for (std::size_t i = 0; i < state.entries.size(); ++i) {
    const auto& entry = state.entries[i];
    if (state.selection.empty() && entry.at("kind") == "windows-user") selected = static_cast<int>(i);
    auto label = entry.at("name").get<std::string>();
    if (entry.at("kind") == "windows-user") label += " (existing setup)";
    else if (entry.value("activity", std::string{}) == "running") label += " (running)";
    else if (entry.value("activity", std::string{}) == "unavailable") label += " (needs attention)";
    const auto wide = Wide(label);
    SendDlgItemMessageW(window, profiles, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide.c_str()));
    if (entry.at("id").get<std::string>() == state.selection) selected = static_cast<int>(i);
  }
  if (!state.entries.empty()) {
    SendDlgItemMessageW(window, profiles, CB_SETCURSEL, selected, 0);
    Select(window, state);
  } else EnableWindow(GetDlgItem(window, play), FALSE);
  if (!state.reply.at("issues").empty()) Text(window, L"Some profiles need attention. Their catalog or session data could not be verified.");
}
void Begin(HWND window, Window& state, Json request) {
  if (state.busy) return;
  if (state.worker.joinable()) state.worker.join();
  state.busy = true; state.error.clear(); state.completed_selection.clear();
  Enable(window, false);
  Text(window, request.at("operation") == "launcher-launch" ? L"Starting game and checking the selected profile…" : L"Loading profiles…");
  try {
  state.worker = std::thread([window, &state, request = std::move(request)] {
    try {
      if (request.at("operation") == "launcher-launch") {
        auto admission = state.admit();
        if (!admission) throw std::runtime_error("The installed runtime could not be admitted.");
        const auto launched = Call(request);
        if (launched.at("profile").at("id") != request.at("id") || launched.at("processId").get<std::uint64_t>() == 0)
          throw std::runtime_error("The game did not confirm the selected profile and process.");
        state.completed_selection = launched.at("profile").at("id").get<std::string>();
        // The shared launch owner reports readiness for this exact ID and process.
        const auto readiness = launched.at("readiness").get<std::string>();
        if (readiness != "ready" && readiness != "ordinary") throw std::runtime_error("The game did not confirm launch readiness.");
      } else if (request.at("operation") != "launcher-state") {
        const auto result = Call(request);
        if (result.contains("profile")) state.completed_selection = result.at("profile").at("id").get<std::string>();
      }
      state.reply = Call({{"operation", "launcher-state"}, {"ensureDefault", true}});
    } catch (const std::exception& error) { state.error = error.what(); }
    catch (...) { state.error = "The profile operation could not finish. Check sessions before retrying a launch."; }
    PostMessageW(window, completed, 0, 0);
  });
  } catch (...) { state.busy = false; Enable(window, true); throw; }
}
LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    state = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }
  try {
    if (state && message == completed) {
      state->worker.join(); state->busy = false; Enable(window, true);
      if (!state->completed_selection.empty()) state->selection = std::move(state->completed_selection);
      if (state->error.empty()) Populate(window, *state);
      else {
        EnableWindow(GetDlgItem(window, play), FALSE);
        Text(window, Wide(state->error));
      }
      return 0;
    }
    if (state && message == WM_COMMAND && !state->busy) {
      const auto id = LOWORD(wparam);
      if (id == profiles && HIWORD(wparam) == CBN_SELCHANGE) { Select(window, *state); return 0; }
      if (id == refresh) { Begin(window, *state, {{"operation", "launcher-state"}}); return 0; }
      std::array<wchar_t, 256> input{};
      GetDlgItemTextW(window, name, input.data(), static_cast<int>(input.size()));
      if (id == create) Begin(window, *state, {{"operation", "create"}, {"name", Utf8(input.data())}, {"gameDirectory", PathText(state->game)}});
      if (id == rename && !state->selection.empty()) {
        for (const auto& entry : state->entries) if (entry.at("id").get<std::string>() == state->selection)
          Begin(window, *state, {{"operation", "rename"}, {"id", state->selection}, {"name", Utf8(input.data())}, {"expectedRevision", entry.at("revision")}});
      }
      if (id == play && !state->selection.empty())
        Begin(window, *state, {{"operation", "launcher-launch"}, {"id", state->selection}, {"gameDirectory", PathText(state->game)}});
      return 0;
    }
    if (state && message == WM_CLOSE && state->busy) { Text(window, L"Please wait for this operation to finish before closing."); return 0; }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
  } catch (const std::exception& error) { Text(window, Wide(error.what())); }
  catch (...) { Text(window, L"The profile window could not complete the operation."); }
  return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace
void ShowWindowsLauncher(const std::filesystem::path& game_directory,
    std::function<std::unique_ptr<LauncherAdmission>()> admit_launch,
    const WindowsLauncherAppearance& appearance) {
  if (!game_directory.is_absolute() || !admit_launch) throw std::invalid_argument("The launcher requires an explicit installation and runtime admission.");
  Window state; state.game = game_directory; state.admit = std::move(admit_launch);
  if (!appearance.app_user_model_id.empty())
    (void)SetCurrentProcessExplicitAppUserModelID(appearance.app_user_model_id.c_str());
  auto icon = [&](int width, int height) -> HICON {
    if (!appearance.icon_module || appearance.icon_resource <= 0) return nullptr;
    return static_cast<HICON>(LoadImageW(appearance.icon_module, MAKEINTRESOURCEW(appearance.icon_resource),
        IMAGE_ICON, width, height, LR_SHARED));
  };
  const auto large_icon = icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  const auto small_icon = icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  WNDCLASSW type{}; type.lpfnWndProc = Procedure; type.hInstance = GetModuleHandleW(nullptr);
  type.hIcon = large_icon;
  type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  type.lpszClassName = L"STFCProfilesLauncherV1";
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("The profile window could not be registered.");
  const auto window = CreateWindowExW(WS_EX_APPWINDOW, type.lpszClassName, L"STFC Profiles",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT, 640, 390,
      nullptr, nullptr, type.hInstance, &state);
  if (!window) throw std::runtime_error("The profile window could not open.");
  if (large_icon) SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large_icon));
  if (small_icon) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
  auto control = [&](const wchar_t* kind, const wchar_t* text, int id, DWORD style, int x, int y, int width, int height) {
    const auto child = CreateWindowExW(0, kind, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
        window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), type.hInstance, nullptr);
    if (!child) throw std::runtime_error("A profile window control could not be created.");
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return child;
  };
  try {
    control(L"STATIC", game_directory.c_str(), 0, SS_PATHELLIPSIS, 20, 18, 590, 24);
    control(L"STATIC", L"Choose a saved setup", 0, 0, 20, 52, 590, 20);
    control(L"COMBOBOX", L"", profiles, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 20, 78, 590, 160);
    control(L"EDIT", L"", name, WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 20, 122, 290, 26);
    control(L"BUTTON", L"New profile", create, WS_TABSTOP, 322, 120, 138, 30);
    control(L"BUTTON", L"Rename", rename, WS_TABSTOP, 472, 120, 138, 30);
    control(L"STATIC", L"Loading profiles…", status, 0, 20, 170, 590, 100);
    control(L"BUTTON", L"Refresh", refresh, WS_TABSTOP, 322, 298, 138, 32);
    control(L"BUTTON", L"Play", play, BS_DEFPUSHBUTTON | WS_TABSTOP, 472, 298, 138, 32);
    ShowWindow(window, SW_SHOWNORMAL);
    Begin(window, state, {{"operation", "launcher-state"}});
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (!IsDialogMessageW(window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
  } catch (...) {
    if (state.worker.joinable()) state.worker.join();
    DestroyWindow(window); throw;
  }
  if (state.worker.joinable()) state.worker.join();
}
} // namespace stfc::profiles
