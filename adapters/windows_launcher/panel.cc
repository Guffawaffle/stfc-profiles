#include "panel.h"
#include "layout.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <exception>
#include <shobjidl.h>
#include <thread>
#include <utility>

namespace stfc::profiles {
namespace windows_ui {
namespace {
constexpr UINT panel_completed = WM_APP + 71;
enum Control {
  browse = 0,
  installation = 501,
  installed,
  choices,
  notes,
  status,
  refresh,
  install,
  close,
  restore,
  progress,
  prereleases,
  details,
  reader_title,
  reader,
  back,
  hint
};
std::wstring PanelWide(std::string_view text) {
  if (text.empty())
    return {};
  const auto count =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (!count)
    throw std::runtime_error("Maintenance text is not valid UTF-8.");
  std::wstring result(count, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), count);
  return result;
}
} // namespace

struct MaintenancePanel::Impl {
  Theme theme;
  HWND window = nullptr, parent = nullptr;
  std::filesystem::path game;
  WindowsMaintenancePanelOptions options;
  WindowsLauncherAppearance appearance;
  WindowsMaintenancePanelSnapshot snapshot;
  WindowsMaintenancePanelRequest request;
  std::string selection, result;
  WindowsMaintenancePanelSnapshot pending;
  std::thread worker;
  std::atomic_bool cancelled = false;
  bool busy = false, external_busy = false, confirming = false, close_requested = false, initialized = false;
  bool pending_valid = false, result_error = false;
  Control reading = browse;
  std::function<void()> changed, close_host;
  WindowsMaintenancePresentation *presentation = nullptr;
  MaintenancePanelLayout layout{ClientSize{620, 566}};

  ~Impl() {
    cancelled = true;
    if (worker.joinable())
      worker.join();
    if (window && IsWindow(window))
      DestroyWindow(window);
  }
  void Notify() {
    if (changed)
      changed();
  }
  void Status(const std::string &text, bool error = false) {
    SetDlgItemTextW(window, status, PanelWide(text).c_str());
    theme.Error(GetDlgItem(window, status), error);
  }
  const WindowsMaintenancePanelChoice *Choice() const {
    const auto at = SendDlgItemMessageW(window, choices, CB_GETCURSEL, 0, 0);
    return at == CB_ERR || static_cast<size_t>(at) >= snapshot.choices.size() ? nullptr : &snapshot.choices[at];
  }
  bool HasSecondary() const {
    return bool(options.secondary_action) && !snapshot.secondary_action_key.empty() &&
           !snapshot.secondary_action_label.empty();
  }
  static bool HasNotes(const WindowsMaintenancePanelChoice *choice) {
    return choice && choice->published && choice->notes.find_first_not_of(" \t\r\n") != std::string::npos;
  }
  void Buttons() {
    const bool enabled = reading == browse && !busy && !external_busy && !confirming && !close_requested;
    const auto *choice = Choice();
    EnableWindow(GetDlgItem(window, choices), enabled && !snapshot.choices.empty());
    EnableWindow(GetDlgItem(window, refresh), enabled);
    EnableWindow(GetDlgItem(window, prereleases), enabled && options.supports_prerelease_filter);
    EnableWindow(GetDlgItem(window, notes), enabled && HasNotes(choice));
    EnableWindow(GetDlgItem(window, details), enabled);
    EnableWindow(GetDlgItem(window, install), enabled && choice && bool(options.install));
    const bool secondary = HasSecondary();
    ShowWindow(GetDlgItem(window, restore),
               reading == browse && (secondary || options.show_restore_button) ? SW_SHOW : SW_HIDE);
    EnableWindow(GetDlgItem(window, restore),
                 enabled && (secondary || (options.show_restore_button && !snapshot.backup_key.empty() && options.restore)));
    SetDlgItemTextW(window, restore,
                   secondary ? PanelWide(snapshot.secondary_action_label).c_str()
                             : layout.dense ? L"Restore" : L"Restore backup");
    SetDlgItemTextW(window, close, L"Close");
  }
  void Page(Control page) {
    // Keep the picker and its selection alive. Neither reading nor returning
    // inspects the installation or invokes any producer action.
    const auto opener = reading;
    reading = page;
    const bool main = reading == browse;
    for (const auto id : {installed, choices, refresh, notes, hint, status, details, progress, close, install})
      ShowWindow(GetDlgItem(window, id), main ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(window, prereleases), main && options.supports_prerelease_filter ? SW_SHOW : SW_HIDE);
    for (const auto id : {reader_title, reader, back})
      ShowWindow(GetDlgItem(window, id), main ? SW_HIDE : SW_SHOW);
    if (main) {
      SetDlgItemTextW(window, reader_title, L"");
      SetDlgItemTextW(window, reader, L"");
    }
    Buttons();
    InvalidateRect(window, nullptr, TRUE);
    SetFocus(GetDlgItem(window, main ? opener : reader));
    Notify();
  }
  void Read(Control source) {
    std::wstring title, text;
    if (source == notes) {
      const auto *choice = Choice();
      if (!HasNotes(choice))
        return;
      title = L"Release notes · " + PanelWide(choice->label);
      text = PanelWide(choice->notes);
    } else {
      title = L"Installation details";
      text = PanelWide(snapshot.installed);
      for (const auto *part : {&result, &snapshot.summary, &snapshot.details})
        if (!part->empty())
          text += (text.empty() ? L"" : L"\r\n\r\n") + PanelWide(*part);
      if (const auto *choice = Choice(); choice && !choice->hint.empty())
        text += L"\r\n\r\n" + PanelWide(choice->label) + L"\r\n" + PanelWide(choice->hint);
    }
    SetDlgItemTextW(window, reader_title, title.c_str());
    SetDlgItemTextW(window, reader, text.c_str());
    ShowScrollBar(GetDlgItem(window, reader), SB_VERT, TRUE);
    SendDlgItemMessageW(window, reader, EM_SETSEL, 0, 0);
    SendDlgItemMessageW(window, reader, EM_SCROLLCARET, 0, 0);
    Page(source);
  }
  void Selected() {
    const auto *choice = Choice();
    selection = choice ? choice->key : std::string{};
    std::wstring guidance;
    if (!choice)
      guidance = snapshot.choices.empty() ? L"No available versions" : L"Choose a version";
    else if (!choice->hint.empty())
      guidance = PanelWide(choice->hint);
    else if (choice->published && !HasNotes(choice))
      guidance = L"Release notes are unavailable for this version.";
    else
      guidance = PanelWide(choice->label);
    SetDlgItemTextW(window, hint, guidance.c_str());
    SetDlgItemTextW(
        window, install,
        PanelWide(choice && !choice->action_label.empty() ? choice->action_label : "Install selected").c_str());
    Buttons();
  }
  void Populate() {
    SetDlgItemTextW(window, installed, PanelWide(snapshot.installed).c_str());
    SendDlgItemMessageW(window, choices, CB_RESETCONTENT, 0, 0);
    int selected = options.require_explicit_choice ? CB_ERR : 0;
    bool found = false;
    for (size_t at = 0; at < snapshot.choices.size(); ++at) {
      const auto &choice = snapshot.choices[at];
      SendDlgItemMessageW(window, choices, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(PanelWide(choice.label).c_str()));
      if (choice.key == selection) {
        selected = static_cast<int>(at);
        found = true;
      } else if (!found && choice.selected)
        selected = static_cast<int>(at);
    }
    if (!snapshot.choices.empty())
      SendDlgItemMessageW(window, choices, CB_SETCURSEL, selected, 0);
    Selected();
    const auto &summary = snapshot.summary.empty() ? snapshot.details : snapshot.summary;
    if (result.empty() || summary.empty())
      Status(result.empty() ? summary : result, result_error || snapshot.warning);
    else if (snapshot.warning && !result_error)
      Status(summary + "\r\n" + result, true);
    else
      Status(result + "\r\n" + summary, result_error || snapshot.warning);
  }
  void Begin(bool inspect, WindowsMaintenancePanelChoice choice = {}, std::string backup = {}, std::string secondary = {}) {
    if (busy || external_busy || reading != browse)
      return;
    if (worker.joinable())
      worker.join();
    busy = true;
    cancelled = false;
    result.clear();
    pending_valid = false;
    result_error = false;
    SetDlgItemTextW(window, hint, inspect ? L"Checking installation" : L"Working…");
    SendDlgItemMessageW(window, progress, PBM_SETMARQUEE, TRUE, 40);
    Status(inspect ? "Checking this installation and available choices…"
                   : "Preparing the selected operation. Review any sessions before continuing.");
    Buttons();
    Notify();
    try {
      worker = std::thread([this, inspect, request = request, choice = std::move(choice), backup = std::move(backup),
                            secondary = std::move(secondary)] {
        const auto cancel = [this] { return cancelled.load(); };
        const auto failed = [this](std::string message) {
          result += (result.empty() ? "" : "\r\n\r\n") + message;
          result_error = true;
        };
        const auto refresh_snapshot = [&] {
          try {
            pending = options.inspect(request, cancel);
            pending_valid = true;
          } catch (const std::exception &error) {
            failed(error.what());
          } catch (...) {
            failed("Could not check the installation. Refresh to try again.");
          }
          if (!pending_valid) {
            // Failed inspection provides no current authority. An operation
            // error, however, still gets one fresh inspection so a verified
            // reopen/repair action can remain available after a partial result.
            pending = {};
            pending.installed = "Installation status unavailable. Refresh to check again.";
            pending_valid = true;
          }
        };
        if (inspect)
          refresh_snapshot();
        else {
          try {
            if (!secondary.empty())
              result = options.secondary_action(secondary, cancel);
            else if (!backup.empty())
              result = options.restore(backup);
            else
              result = options.install(choice, cancel);
          } catch (const std::exception &error) {
            failed(error.what());
          } catch (...) {
            failed("The operation did not finish. Check the installation before trying again.");
          }
          if (!cancelled)
            refresh_snapshot();
        }
        PostMessageW(window, panel_completed, 0, 0);
      });
    } catch (...) {
      busy = false;
      SendDlgItemMessageW(window, progress, PBM_SETMARQUEE, FALSE, 0);
      Buttons();
      Notify();
      throw;
    }
  }
  void Close() {
    close_requested = true;
    cancelled = true;
    if (busy || confirming) {
      Status("Close requested. Waiting for safe completion; finish any open session review.");
      Buttons();
      Notify();
      return;
    }
    if (parent) {
      if (close_host)
        close_host();
    } else
      DestroyWindow(window);
  }
  void PlaceControls() {
    RECT client{};
    GetClientRect(window, &client);
    layout = MaintenancePanelLayout({MulDiv(client.right, 96, theme.dpi), MulDiv(client.bottom, 96, theme.dpi)});
    const auto place = [&](int id, Box box, Font font = Font::Body) { theme.Place(GetDlgItem(window, id), box, font); };
    auto installed_box = layout.installed;
    if (!options.supports_prerelease_filter)
      installed_box.width = layout.width - 48;
    place(installed, installed_box, layout.dense ? Font::Small : Font::Body);
    place(prereleases, layout.prereleases);
    place(choices, layout.choices);
    SendDlgItemMessageW(window, choices, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), theme.Px(layout.dense ? 22 : 30));
    SendDlgItemMessageW(window, choices, CB_SETITEMHEIGHT, 0, theme.Px(layout.dense ? 22 : 30));
    place(notes, layout.notes, Font::Strong);
    place(details, layout.details, Font::Strong);
    place(hint, layout.hint, layout.dense ? Font::Small : Font::Strong);
    place(status, layout.status, layout.dense ? Font::Small : Font::Body);
    place(reader_title, layout.reader_title, Font::Strong);
    place(reader, layout.reader);
    place(back, layout.back, Font::Strong);
    place(progress, layout.progress);
    place(refresh, layout.refresh, layout.dense ? Font::Small : Font::Strong);
    place(restore, layout.restore, layout.dense ? Font::Small : Font::Strong);
    place(close, layout.close, layout.dense ? Font::Small : Font::Strong);
    place(install, layout.install, layout.dense ? Font::Small : Font::Strong);
    place(installation, layout.installation, Font::Small);
    Buttons();
    InvalidateRect(window, nullptr, TRUE);
  }
  void Initialize() {
    theme.Attach(window);
    const auto make = [&](const wchar_t *kind, const wchar_t *text, int id, DWORD style, Font font = Font::Body,
                          bool surface = true) {
      return theme.Control(window, kind, text, id, style, {0, 0, 1, 1}, font, surface);
    };
    make(L"STATIC", L"Inspecting installation…", installed, SS_NOPREFIX | SS_ENDELLIPSIS);
    make(L"COMBOBOX", L"", choices, CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP);
    make(L"BUTTON", L"Refresh", refresh, BS_OWNERDRAW | WS_TABSTOP, Font::Strong);
    make(L"BUTTON", L"Include prereleases", prereleases, BS_AUTOCHECKBOX | WS_TABSTOP);
    ShowWindow(GetDlgItem(window, prereleases), options.supports_prerelease_filter ? SW_SHOW : SW_HIDE);
    SendDlgItemMessageW(window, prereleases, BM_SETCHECK, BST_UNCHECKED, 0);
    make(L"BUTTON", L"Release notes", notes, BS_OWNERDRAW | WS_TABSTOP, Font::Strong);
    make(L"STATIC", L"", hint, SS_NOPREFIX, Font::Strong, false);
    make(L"STATIC", L"", status, SS_NOPREFIX, Font::Body, false);
    make(PROGRESS_CLASSW, L"", progress, PBS_MARQUEE, Font::Body, false);
    make(L"BUTTON", L"Installation details", details, BS_OWNERDRAW | WS_TABSTOP, Font::Strong);
    make(L"BUTTON", L"Restore backup", restore, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
    make(L"BUTTON", L"Close", close, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
    make(L"BUTTON", L"Install selected", install, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
    theme.Muted(
        make(L"EDIT", game.c_str(), installation, ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, Font::Small, false));
    make(L"STATIC", L"", reader_title, SS_NOPREFIX | SS_CENTERIMAGE | SS_ENDELLIPSIS, Font::Strong);
    make(L"EDIT", L"", reader, ES_READONLY | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP);
    make(L"BUTTON", L"Back to Mod", back, BS_OWNERDRAW | WS_TABSTOP, Font::Strong);
    for (const auto id : {reader_title, reader, back})
      ShowWindow(GetDlgItem(window, id), SW_HIDE);
    initialized = true;
  }
  static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto *state = reinterpret_cast<Impl *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      state = static_cast<Impl *>(reinterpret_cast<CREATESTRUCTW *>(lparam)->lpCreateParams);
      state->window = window;
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }
    if (!state)
      return DefWindowProcW(window, message, wparam, lparam);
    try {
      if (state->presentation) {
        LRESULT result = 0;
        if (state->presentation->HandleMessage(window, message, wparam, lparam, result))
          return result;
      }
      if (const auto color = state->theme.Colors(message, wparam, lparam))
        return color;
      switch (message) {
      case WM_PAINT:
        if (state->reading != browse)
          state->theme.Paint(window, {state->layout.reader_card}, state->layout.height - 32, state->appearance,
                             state->options.heading.c_str(), L"", L"INSTALLATION", {}, true);
        else
          state->theme.Paint(window, {state->layout.picker_card}, state->layout.footer,
                             state->appearance, state->options.heading.c_str(),
                             L"Choose a version to review before installing.",
                             L"INSTALLATION", {}, state->layout.compact);
        return 0;
      case WM_ERASEBKGND:
        return 1;
      case WM_DRAWITEM: {
        const auto &item = *reinterpret_cast<DRAWITEMSTRUCT *>(lparam);
        if (state->theme.DrawButton(item, install) ||
            state->theme.DrawCombo(item, state->busy ? L"Loading…" : state->snapshot.choices.empty()
                                                                           ? L"No available versions"
                                                                           : L"Choose a version"))
          return TRUE;
        break;
      }
      case WM_MEASUREITEM:
        if (wparam == choices) {
          reinterpret_cast<MEASUREITEMSTRUCT *>(lparam)->itemHeight = state->theme.Px(state->layout.dense ? 22 : 30);
          return TRUE;
        }
        break;
      case DM_GETDEFID:
        return state->reading == browse ? MAKELRESULT(install, DC_HASDEFID) : 0;
      case WM_COMMAND: {
        const auto id = LOWORD(wparam);
        if (state->reading != browse) {
          if ((id == back && HIWORD(wparam) == BN_CLICKED) || id == IDCANCEL)
            state->Page(browse);
          return 0;
        }
        if (id == close || id == IDCANCEL) {
          if (state->parent && state->close_host)
            state->close_host();
          else
            state->Close();
          return 0;
        }
        if (state->busy || state->external_busy || state->confirming || state->close_requested) {
          if (id == prereleases)
            SendDlgItemMessageW(window, prereleases, BM_SETCHECK,
                                state->request.include_prereleases ? BST_CHECKED : BST_UNCHECKED, 0);
          return 0;
        }
        if ((id == notes || id == details) && HIWORD(wparam) == BN_CLICKED) {
          state->Read(static_cast<Control>(id));
          return 0;
        }
        if (id == prereleases && HIWORD(wparam) == BN_CLICKED && state->options.supports_prerelease_filter) {
          const bool include = SendDlgItemMessageW(window, prereleases, BM_GETCHECK, 0, 0) == BST_CHECKED;
          if (include == state->request.include_prereleases)
            return 0;
          state->request.include_prereleases = include;
          state->selection.clear();
          state->snapshot.choices.clear();
          state->snapshot.backup_key.clear();
          state->snapshot.backup_confirmation.clear();
          state->snapshot.secondary_action_key.clear();
          state->snapshot.secondary_action_label.clear();
          state->snapshot.secondary_action_confirmation.clear();
          SendDlgItemMessageW(window, choices, CB_RESETCONTENT, 0, 0);
          state->Selected();
          state->Begin(true);
          return 0;
        }
        if (id == choices && HIWORD(wparam) == CBN_SELCHANGE) {
          state->Selected();
          return 0;
        }
        if (id == refresh) {
          state->Begin(true);
          return 0;
        }
        const bool secondary = id == restore && state->HasSecondary();
        if ((id == install && state->Choice() && state->options.install) || secondary ||
            (id == restore && state->options.show_restore_button && !state->snapshot.backup_key.empty() &&
             state->options.restore)) {
          const bool backup = id == restore && !secondary;
          auto choice = id == restore ? WindowsMaintenancePanelChoice{} : *state->Choice();
          auto key = state->snapshot.backup_key;
          auto secondary_key = state->snapshot.secondary_action_key;
          auto prompt = secondary ? state->snapshot.secondary_action_confirmation
                                  : backup ? state->snapshot.backup_confirmation : choice.confirmation;
          if (secondary && prompt.empty()) {
            state->Begin(false, {}, {}, std::move(secondary_key));
            return 0;
          }
          if (prompt.empty())
            prompt = "Continue with the selected operation?";
          state->confirming = true;
          state->Buttons();
          state->Notify();
          const auto answer =
              MessageBoxW(window, PanelWide(prompt).c_str(), secondary ? L"Confirm action"
                                                                     : backup ? L"Restore backup" : L"Confirm installation",
                          MB_OKCANCEL | MB_ICONINFORMATION | MB_DEFBUTTON2);
          state->confirming = false;
          state->Buttons();
          state->Notify();
          if (state->close_requested)
            state->Close();
          else if (answer == IDOK)
            state->Begin(false, std::move(choice), backup ? std::move(key) : std::string{},
                         secondary ? std::move(secondary_key) : std::string{});
          return 0;
        }
        break;
      }
      case panel_completed:
        if (state->worker.joinable())
          state->worker.join();
        if (state->pending_valid)
          state->snapshot = std::exchange(state->pending, WindowsMaintenancePanelSnapshot{});
        state->busy = false;
        SendDlgItemMessageW(window, progress, PBM_SETMARQUEE, FALSE, 0);
        state->Populate();
        state->Notify();
        if (state->close_requested)
          state->Close();
        return 0;
      case WM_CLOSE:
        if (state->parent && state->close_host)
          state->close_host();
        else
          state->Close();
        return 0;
      case WM_DPICHANGED:
        if (!state->parent) {
          state->theme.DpiChanged(window, wparam, lparam);
          state->Fit();
        }
        return 0;
      case WM_SETTINGCHANGE:
      case WM_THEMECHANGED:
        if (!state->parent) {
          state->theme.Attach(window);
          state->Fit();
        }
        return 0;
      case WM_WINDOWPOSCHANGED:
        if (!state->parent && state->initialized && state->theme.WorkAreaChanged(window))
          state->Fit();
        break;
      case WM_DESTROY:
        if (!state->parent && state->initialized)
          PostQuitMessage(0);
        return 0;
      case WM_NCDESTROY:
        state->window = nullptr;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
      }
    } catch (const std::exception &error) {
      if (GetDlgItem(window, status))
        state->Status(error.what(), true);
      else
        return -1;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }
  void Fit() {
    const auto available = theme.AvailableClient(window);
    const auto width = std::min(886, available.width), height = std::min(576, available.height);
    (void)MaintenancePanelLayout({width, height});
    theme.SizeWindow(window, width, height);
    PlaceControls();
  }
};

MaintenancePanel::MaintenancePanel(HWND parent, const std::filesystem::path &game,
                                   const WindowsMaintenancePanelOptions &options,
                                   const WindowsLauncherAppearance &appearance, std::function<void()> changed,
                                   std::function<void()> close_callback)
    : impl_(std::make_unique<Impl>()) {
  if (!game.is_absolute() || !options.inspect)
    throw std::invalid_argument("Maintenance requires an explicit installation and inspection producer.");
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS};
  if (!InitCommonControlsEx(&controls))
    throw std::runtime_error("The maintenance controls could not be initialized.");
  auto &state = *impl_;
  state.parent = parent;
  state.game = game;
  state.options = options;
  state.appearance = appearance;
  state.changed = std::move(changed);
  state.close_host = std::move(close_callback);
  WNDCLASSW type{};
  type.lpfnWndProc = Impl::Procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  type.lpszClassName = parent ? L"STFCProfilesMaintenancePanelChildV1" : L"STFCProfilesMaintenancePanelV1";
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    throw std::runtime_error("The maintenance panel could not be registered.");
  state.window = CreateWindowExW(
      parent ? WS_EX_CONTROLPARENT : WS_EX_APPWINDOW, type.lpszClassName, options.title.c_str(),
      parent ? WS_CHILD | WS_CLIPCHILDREN : WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
      parent ? 0 : CW_USEDEFAULT, parent ? 0 : CW_USEDEFAULT, 886, 576, parent, nullptr, type.hInstance, &state);
  if (!state.window)
    throw std::runtime_error("The maintenance panel could not be created.");
  if (!parent && appearance.icon_module && appearance.icon_resource > 0) {
    const auto icon = [&](int width, int height) {
      return LoadImageW(appearance.icon_module, MAKEINTRESOURCEW(appearance.icon_resource), IMAGE_ICON, width, height,
                        LR_SHARED);
    };
    SendMessageW(state.window, WM_SETICON, ICON_BIG,
                 reinterpret_cast<LPARAM>(icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON))));
    SendMessageW(state.window, WM_SETICON, ICON_SMALL,
                 reinterpret_cast<LPARAM>(icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON))));
  }
  state.Initialize();
  if (!parent)
    state.Fit();
  else {
    RECT client{0, 0, state.theme.Px(620), state.theme.Px(566)};
    Place(client, state.theme.dpi);
  }
  state.Begin(true);
}
MaintenancePanel::~MaintenancePanel() = default;
HWND MaintenancePanel::Window() const noexcept { return impl_->window; }
bool MaintenancePanel::Busy() const noexcept { return impl_->busy || impl_->confirming; }
bool MaintenancePanel::Reading() const noexcept { return impl_->reading != browse; }
void MaintenancePanel::RequestClose() { impl_->Close(); }
void MaintenancePanel::ExternalBusy(bool busy) {
  impl_->external_busy = busy;
  impl_->Buttons();
}
void MaintenancePanel::Place(RECT bounds, UINT dpi) {
  const auto width = MulDiv(bounds.right - bounds.left, 96, dpi), height = MulDiv(bounds.bottom - bounds.top, 96, dpi);
  (void)MaintenancePanelLayout({width, height});
  impl_->theme.Attach(impl_->window, dpi);
  SetWindowPos(impl_->window, nullptr, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
               SWP_NOZORDER | SWP_NOACTIVATE);
  impl_->PlaceControls();
}
void MaintenancePanel::Fit() { impl_->Fit(); }
void MaintenancePanel::Presentation(WindowsMaintenancePresentation *presentation) {
  impl_->presentation = presentation;
}
bool MaintenancePanel::Translate(MSG &message) {
  if (message.message != WM_KEYDOWN || (message.wParam != VK_RETURN && message.wParam != VK_ESCAPE))
    return false;
  auto &state = *impl_;
  const auto owner = Reading() && state.parent ? state.parent : state.window;
  if (message.hwnd != owner && !IsChild(owner, message.hwnd))
    return false;
  if (Reading()) {
    if (message.wParam == VK_ESCAPE || message.hwnd == GetDlgItem(state.window, back))
      state.Page(browse);
    return true;
  }
  if (message.hwnd == GetDlgItem(state.window, reader) || message.hwnd == GetDlgItem(state.window, back))
    return true;
  if (SendDlgItemMessageW(state.window, choices, CB_GETDROPPEDSTATE, 0, 0))
    return false;
  if (message.wParam == VK_ESCAPE) {
    if (state.parent && state.close_host)
      state.close_host();
    else
      state.Close();
    return true;
  }
  if (state.busy || state.external_busy || state.confirming || state.close_requested)
    return true;
  auto target = message.hwnd;
  wchar_t kind[32]{};
  GetClassNameW(target, kind, 32);
  if (_wcsicmp(kind, L"Button"))
    target = GetDlgItem(state.window, install);
  if (IsWindowEnabled(target))
    SendMessageW(target, BM_CLICK, 0, 0);
  return true;
}
} // namespace windows_ui

void ShowWindowsMaintenancePanel(const std::filesystem::path &game, const WindowsMaintenancePanelOptions &options,
                                 const WindowsLauncherAppearance &appearance) {
  windows_ui::ThreadDpiScope dpi;
  WindowsMaintenancePresentation presentation(game, "repair");
  if (presentation.Existing())
    return;
  if (!appearance.app_user_model_id.empty())
    (void)SetCurrentProcessExplicitAppUserModelID(appearance.app_user_model_id.c_str());
  windows_ui::MaintenancePanel panel(nullptr, game, options, appearance);
  panel.Presentation(&presentation);
  presentation.Attach(panel.Window(), [&] { panel.Fit(); });
  if (!presentation.Present()) {
    panel.RequestClose();
    throw std::runtime_error("The maintenance panel could not be made visible.");
  }
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    if (!panel.Translate(message) && !IsDialogMessageW(panel.Window(), &message)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }
}
} // namespace stfc::profiles
