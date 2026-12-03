// Native presentation only. Live session identity, reservation, close and
// relaunch belong to the shared maintenance coordinator.
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/catalog.h"

#include <Windows.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <algorithm>
#include <deque>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace stfc::profiles {
namespace {
constexpr UINT event_ready = WM_APP + 43;
enum Control { sessions = 201, summary, status, progress, reopen, confirm, cancel, refresh };
enum class Operation { Inspect, Run, Restore, Retry };

std::wstring Wide(std::string_view text) {
  if (text.empty()) return {};
  const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), nullptr, 0);
  if (!length) throw std::runtime_error("Session text is not valid UTF-8.");
  std::wstring result(length, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
      result.data(), length)) throw std::runtime_error("Session text could not be displayed.");
  return result;
}

struct Event {
  MaintenancePlan plan;
  bool finished = false;
  bool inspection = false, inspected = false;
  bool accepted = false, applied = false, completed = false, terminal = false;
  std::string error;
};
struct Window {
  std::filesystem::path root, game;
  WindowsMaintenanceOptions options;
  std::unique_ptr<MaintenanceCoordinator> coordinator;
  std::thread worker;
  std::mutex mutex;
  std::deque<Event> events;
  MaintenancePlan plan;
  WindowsMaintenanceResult result;
  // Only the operation worker accesses these between joined operations.
  bool accepted = false, applied = false, finalized = false, accepted_failed = false;
  // Only the UI thread accesses these fields.
  bool busy = false, inspecting = false, preview_valid = false, close_after_inspect = false;
  bool terminal = false, restore = false, retry = false;
};

void Queue(HWND window, Window& state, Event event) {
  {
    std::lock_guard lock(state.mutex);
    state.events.push_back(std::move(event));
  }
  // The immutable event is consumed by the UI thread; the worker never reads or
  // writes controls, nor passes pointers whose lifetime is owned by a message.
  PostMessageW(window, event_ready, 0, 0);
}

bool FailedRestart(const MaintenanceSession& session) {
  return session.phase == "restart-failed" || session.phase == "restart_failed";
}
bool HasFailedRestarts(const MaintenancePlan& plan) {
  return std::any_of(plan.sessions.begin(), plan.sessions.end(), FailedRestart);
}
bool NeedsAttention(const MaintenancePlan& plan) {
  return std::any_of(plan.sessions.begin(), plan.sessions.end(), [](const auto& session) {
    return session.phase == "needs-attention";
  });
}
bool HasStoppedSessions(const MaintenancePlan& plan) {
  return std::any_of(plan.sessions.begin(), plan.sessions.end(), [](const auto& session) {
    return session.phase == "stopped" || FailedRestart(session);
  });
}
std::wstring ProgressText(const MaintenancePlan& plan) {
  const auto total = plan.sessions.size();
  if (plan.phase == "closing") {
    const auto stopped = std::count_if(plan.sessions.begin(), plan.sessions.end(), [](const auto& session) {
      return session.phase == "stopped";
    });
    return L"Closing sessions: " + std::to_wstring(stopped) + L" / " + std::to_wstring(total);
  }
  if (plan.phase == "restarting") {
    const auto started = std::count_if(plan.sessions.begin(), plan.sessions.end(), [](const auto& session) {
      return session.phase == "restarted" || session.phase == "ready" || session.phase == "started";
    });
    return L"Restarting sessions: " + std::to_wstring(started) + L" / " + std::to_wstring(total);
  }
  if (plan.phase == "applying" || plan.phase == "updating") return L"Installing the verified update…";
  return {};
}
std::wstring Phase(std::string_view phase) {
  if (phase == "preview" || phase == "running") return L"Running";
  if (phase == "closing") return L"Closing";
  if (phase == "stopped") return L"Stopped";
  if (phase == "restarting") return L"Restarting";
  if (phase == "restarted" || phase == "ready" || phase == "started") return L"Started";
  if (phase == "restart-failed" || phase == "restart_failed") return L"Restart failed";
  if (phase == "close-failed" || phase == "close_failed" || phase == "needs-attention") return L"Needs attention";
  return Wide(phase);
}
std::wstring Action(const Window& state) {
  if (state.retry) return L"Retry failed sessions";
  if (state.restore) return L"Reopen stopped sessions";
  const auto count = std::to_wstring(state.plan.sessions.size());
  return state.options.update ? L"Update and restart " + count : L"Restart " + count + L" sessions";
}

void RowText(HWND list, int row, int column, const std::wstring& text) {
  LVITEMW item{}; item.iSubItem = column; item.pszText = const_cast<wchar_t*>(text.c_str());
  SendMessageW(list, LVM_SETITEMTEXTW, row, reinterpret_cast<LPARAM>(&item));
}
void Populate(HWND window, Window& state) {
  const auto list = GetDlgItem(window, sessions);
  const auto top = static_cast<int>(SendMessageW(list, LVM_GETTOPINDEX, 0, 0));
  SendMessageW(list, WM_SETREDRAW, FALSE, 0);
  SendMessageW(list, LVM_DELETEALLITEMS, 0, 0);
  std::size_t ordinary = 0, changed = 0;
  for (std::size_t index = 0; index < state.plan.sessions.size(); ++index) {
    const auto& session = state.plan.sessions[index];
    if (session.profile_id.empty()) ++ordinary;
    if (state.plan.phase == "restarting" || state.plan.phase == "restart-failed" || state.plan.phase == "complete") {
      if (session.phase == "ready" || session.phase == "started" || session.phase == "restarted" || FailedRestart(session)) ++changed;
    } else if (session.phase == "stopped" || session.phase == "close-failed") ++changed;
    auto label = Wide(session.label.empty() ? (session.profile_id.empty() ? "Ordinary login" : session.profile_id) : session.label);
    LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = static_cast<int>(index); item.pszText = label.data();
    SendMessageW(list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
    RowText(list, item.iItem, 1, session.profile_id.empty() ? L"Ordinary" : L"Profile");
    RowText(list, item.iItem, 2, std::to_wstring(session.restarted_process_id ? session.restarted_process_id : session.process_id));
    RowText(list, item.iItem, 3, Phase(session.phase));
    RowText(list, item.iItem, 4, Wide(session.message));
  }
  if (top > 0 && top < static_cast<int>(state.plan.sessions.size()))
    SendMessageW(list, LVM_ENSUREVISIBLE, top, FALSE);
  SendMessageW(list, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(list, nullptr, TRUE);
  const auto count = state.plan.sessions.size();
  const auto text = std::to_wstring(count) + L" session" + (count == 1 ? L"" : L"s") + L" · "
      + std::to_wstring(count - ordinary) + L" profile" + (count - ordinary == 1 ? L"" : L"s")
      + L" + " + std::to_wstring(ordinary) + L" ordinary";
  SetDlgItemTextW(window, summary, text.c_str());
  SendDlgItemMessageW(window, progress, PBM_SETRANGE32, 0, std::max<std::size_t>(count, 1));
  SendDlgItemMessageW(window, progress, PBM_SETPOS, changed, 0);
  auto detail = ProgressText(state.plan);
  if (!state.plan.message.empty()) {
    if (!detail.empty()) detail += L"\n";
    detail += Wide(state.plan.message);
  }
  if (!detail.empty()) SetDlgItemTextW(window, status, detail.c_str());
}

void Controls(HWND window, Window& state) {
  EnableWindow(GetDlgItem(window, reopen), state.options.update && !state.busy && !state.result.accepted && !state.terminal);
  EnableWindow(GetDlgItem(window, refresh), !state.busy && !state.result.accepted && !state.terminal);
  EnableWindow(GetDlgItem(window, cancel), !state.busy || state.inspecting);
  SetDlgItemTextW(window, cancel, state.result.accepted || state.terminal ? L"Close" : L"Cancel");
  bool enabled = !state.busy && state.preview_valid && !state.terminal && !state.result.completed
      && (!state.plan.sessions.empty() || state.options.update);
  if (!state.result.accepted && NeedsAttention(state.plan)) enabled = false;
  if (state.result.accepted) enabled = enabled && (state.restore || state.retry);
  EnableWindow(GetDlgItem(window, confirm), enabled);
  std::wstring action = Action(state);
  if (!state.restore && !state.retry && state.options.update
      && SendDlgItemMessageW(window, reopen, BM_GETCHECK, 0, 0) != BST_CHECKED)
    action = L"Close sessions and update";
  SetDlgItemTextW(window, confirm, action.c_str());
}

void Begin(HWND window, Window& state, Operation operation, bool reopen_sessions) {
  if (state.busy) return;
  if (state.worker.joinable()) state.worker.join();
  state.busy = true;
  state.inspecting = operation == Operation::Inspect;
  Controls(window, state);
  SetDlgItemTextW(window, status, operation == Operation::Inspect ? L"Inspecting running sessions…"
      : operation == Operation::Run ? L"Checking the displayed session plan…" : L"Reopening stopped sessions…");
  try {
    state.worker = std::thread([window, &state, operation, reopen_sessions] {
      Event finished;
      finished.inspection = operation == Operation::Inspect;
      MaintenancePlan last_reported;
      bool has_reported = false, continuation_lost = false;
      const auto report = [&](const MaintenancePlan& plan) {
        last_reported = plan; has_reported = true;
        Event event; event.plan = plan; Queue(window, state, std::move(event));
      };
      try {
        if (operation == Operation::Inspect) {
          if (state.coordinator) state.coordinator->Refresh();
          else state.coordinator = std::make_unique<MaintenanceCoordinator>(state.root, state.game);
          finished.inspected = true;
        } else if (operation == Operation::Run) {
          state.coordinator->SetReopen(reopen_sessions);
          state.coordinator->Reserve();
          state.accepted = true;
          try {
            if (state.options.accepted) state.options.accepted(state.coordinator->Plan(), reopen_sessions);
          } catch (...) { state.accepted_failed = true; throw; }
          state.coordinator->Close(report);
          if (state.options.update) {
            state.coordinator->WithStoppedInstallation(state.options.apply, report);
            state.applied = true;
            if (state.options.after_apply) state.options.after_apply(*state.coordinator, report);
            state.finalized = true;
          }
          if (reopen_sessions) {
            if (state.options.restart) state.options.restart(*state.coordinator, report, false);
            else state.coordinator->Restart(report);
          }
          finished.completed = !HasFailedRestarts(state.coordinator->Plan());
        } else {
          if (state.accepted_failed) throw std::runtime_error("The producer handoff failed. Close this window and start the game normally.");
          if (operation == Operation::Restore) state.coordinator->SelectStoppedForReopen();
          if (state.applied && !state.finalized && state.options.after_apply) {
            state.options.after_apply(*state.coordinator, report);
            state.finalized = true;
          }
          if (state.options.restart) state.options.restart(*state.coordinator, report, operation == Operation::Retry);
          else state.coordinator->Restart(report, operation == Operation::Retry);
          finished.completed = !HasFailedRestarts(state.coordinator->Plan());
        }
        if (finished.completed) state.coordinator->Release();
      } catch (const CatalogError& error) {
        finished.completed = false;
        finished.error = error.what();
        continuation_lost = error.Code() == "maintenance_continuation_lost";
        if (continuation_lost) state.accepted_failed = true;
      } catch (const std::exception& error) { finished.completed = false; finished.error = error.what(); }
      catch (...) { finished.completed = false; finished.error = "The session operation could not finish. Check the session list before retrying."; }
      if (continuation_lost && has_reported) finished.plan = std::move(last_reported);
      else if (state.coordinator) finished.plan = state.coordinator->Plan();
      finished.accepted = state.accepted; finished.applied = state.applied;
      finished.terminal = state.accepted_failed;
      finished.finished = true;
      Queue(window, state, std::move(finished));
    });
  } catch (...) { state.busy = false; Controls(window, state); throw; }
}

LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    state = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }
  try {
    if (state && message == event_ready) {
      std::deque<Event> events;
      { std::lock_guard lock(state->mutex); events.swap(state->events); }
      for (auto& event : events) {
        state->plan = std::move(event.plan);
        if (event.finished) {
          if (state->worker.joinable()) state->worker.join();
          state->busy = false;
          state->inspecting = false;
          if (event.inspection) state->preview_valid = event.inspected;
          state->result.accepted = event.accepted; state->result.applied = event.applied;
          state->result.completed = event.completed; state->result.error = std::move(event.error);
          state->result.plan = state->plan;
          state->terminal = event.terminal;
          if (!event.inspection && !event.accepted && !state->result.error.empty()) state->preview_valid = false;
          state->retry = !event.terminal && HasFailedRestarts(state->plan);
          state->restore = !event.terminal && !state->retry && event.accepted && !event.completed && HasStoppedSessions(state->plan);
        }
        Populate(window, *state);
        if (event.finished) {
          if (!state->result.error.empty()) SetDlgItemTextW(window, status, Wide(state->result.error).c_str());
          else if (state->result.completed) {
            std::wstring detail = state->options.update && state->result.applied
                ? L"The update is installed. The session results are shown above."
                : state->options.update ? L"The update was not installed. Stopped sessions were reopened; see the results above."
                                        : L"The session restart is complete. Results are shown above.";
            if (!state->plan.message.empty()) detail += L"\n" + Wide(state->plan.message);
            SetDlgItemTextW(window, status, detail.c_str());
          }
          else if (!state->result.accepted) SetDlgItemTextW(window, status,
              NeedsAttention(state->plan) ? L"Some sessions need attention. Close those sessions manually, then Refresh before continuing."
              : L"Only the listed running sessions will close. Saved profiles that are not running stay closed.");
          Controls(window, *state);
          if (state->close_after_inspect && !state->result.accepted) DestroyWindow(window);
        }
      }
      return 0;
    }
    if (state && message == WM_COMMAND) {
      const auto id = LOWORD(wparam);
      if (id == cancel) { SendMessageW(window, WM_CLOSE, 0, 0); return 0; }
      if (state->busy) return 0;
      if (id == reopen) { Controls(window, *state); return 0; }
      if (id == refresh && !state->result.accepted && !state->terminal) Begin(window, *state, Operation::Inspect, true);
      if (id == confirm && !state->terminal && !state->result.completed) {
        if (!state->preview_valid || !IsWindowEnabled(GetDlgItem(window, confirm))) return 0;
        const auto operation = state->retry ? Operation::Retry : state->restore ? Operation::Restore : Operation::Run;
        if (operation == Operation::Run && state->result.accepted) return 0;
        const bool selected = SendDlgItemMessageW(window, reopen, BM_GETCHECK, 0, 0) == BST_CHECKED;
        Begin(window, *state, operation, selected);
      }
      return 0;
    }
    if (state && message == WM_CLOSE) {
      if (state->busy) {
        if (state->inspecting) state->close_after_inspect = true;
        SetDlgItemTextW(window, status, L"Please wait for the current operation to finish before closing.");
        return 0;
      }
      DestroyWindow(window); return 0;
    }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
  } catch (const std::exception& error) { SetDlgItemTextW(window, status, Wide(error.what()).c_str()); }
  catch (...) { SetDlgItemTextW(window, status, L"The session window could not complete the operation."); }
  return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace

WindowsMaintenanceResult ShowWindowsMaintenance(const std::filesystem::path& root,
    const std::filesystem::path& game_directory, const WindowsMaintenanceOptions& options) {
  if (!root.is_absolute() || !game_directory.is_absolute())
    throw std::invalid_argument("Session maintenance requires an explicit catalog and installation.");
  if (options.update && (!options.apply || !options.restart))
    throw std::invalid_argument("An update requires verified apply and new-host restart operations.");
  INITCOMMONCONTROLSEX common{sizeof(common), ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS};
  if (!InitCommonControlsEx(&common)) throw std::runtime_error("The session window controls could not start.");
  Window state; state.root = root; state.game = game_directory; state.options = options;
  if (!options.appearance.app_user_model_id.empty())
    (void)SetCurrentProcessExplicitAppUserModelID(options.appearance.app_user_model_id.c_str());
  const auto icon = [&](int x, int y) -> HICON {
    if (!options.appearance.icon_module || options.appearance.icon_resource <= 0) return nullptr;
    return static_cast<HICON>(LoadImageW(options.appearance.icon_module,
        MAKEINTRESOURCEW(options.appearance.icon_resource), IMAGE_ICON, x, y, LR_SHARED));
  };
  const auto large_icon = icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  const auto small_icon = icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  WNDCLASSW type{}; type.lpfnWndProc = Procedure; type.hInstance = GetModuleHandleW(nullptr);
  type.hIcon = large_icon; type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1); type.lpszClassName = L"STFCProfilesMaintenanceV1";
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    throw std::runtime_error("The session window could not be registered.");
  constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT bounds{0, 0, 880, 555}; AdjustWindowRectEx(&bounds, style, FALSE, WS_EX_APPWINDOW);
  auto title = options.update ? std::wstring{L"Update STFC Mod"} : std::wstring{L"Restart STFC sessions"};
  if (options.update && !options.target_label.empty()) title += L" · " + Wide(options.target_label);
  const auto window = CreateWindowExW(WS_EX_APPWINDOW, type.lpszClassName,
      title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
      bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr, nullptr, type.hInstance, &state);
  if (!window) throw std::runtime_error("The session window could not open.");
  if (large_icon) SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large_icon));
  if (small_icon) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
  const auto control = [&](const wchar_t* kind, const wchar_t* text, int id, DWORD extra,
                           int x, int y, int width, int height) {
    const auto child = CreateWindowExW(0, kind, text, WS_CHILD | WS_VISIBLE | extra, x, y, width, height,
        window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), type.hInstance, nullptr);
    if (!child) throw std::runtime_error("A session window control could not be created.");
    SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return child;
  };
  try {
    control(L"STATIC", game_directory.c_str(), 0, SS_PATHELLIPSIS, 20, 16, 840, 24);
    control(L"STATIC", L"Inspecting running sessions…", summary, 0, 20, 46, 840, 24);
    const auto detail = options.update ? L"The update changes this installation for every profile. Only the sessions below will close."
                                      : L"Restart the sessions currently using this installation. Other saved profiles stay closed.";
    control(L"STATIC", detail, 0, 0, 20, 78, 840, 34);
    const auto list = control(WC_LISTVIEWW, L"", sessions,
        WS_BORDER | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 20, 118, 840, 266);
    SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    const wchar_t* labels[] = {L"Session", L"Type", L"PID", L"Status", L"Details"};
    const int widths[] = {260, 80, 65, 125, 280};
    for (int index = 0; index != 5; ++index) {
      LVCOLUMNW column{}; column.mask = LVCF_TEXT | LVCF_WIDTH; column.pszText = const_cast<wchar_t*>(labels[index]);
      column.cx = widths[index]; SendMessageW(list, LVM_INSERTCOLUMNW, index, reinterpret_cast<LPARAM>(&column));
    }
    control(L"STATIC", L"", status, 0, 20, 398, 840, 44);
    control(PROGRESS_CLASSW, L"", progress, 0, 20, 448, 840, 16);
    control(L"BUTTON", L"Reopen these sessions after updating", reopen, BS_AUTOCHECKBOX | WS_TABSTOP, 20, 474, 500, 22);
    if (!options.update) SetDlgItemTextW(window, reopen, L"Reopen these running sessions");
    SendDlgItemMessageW(window, reopen, BM_SETCHECK, BST_CHECKED, 0);
    if (!options.update) EnableWindow(GetDlgItem(window, reopen), FALSE);
    control(L"BUTTON", L"Refresh", refresh, WS_TABSTOP, 20, 512, 100, 30);
    control(L"BUTTON", L"Cancel", cancel, WS_TABSTOP, 510, 512, 110, 30);
    control(L"BUTTON", L"Checking…", confirm, BS_DEFPUSHBUTTON | WS_TABSTOP, 630, 512, 230, 30);
    ShowWindow(window, SW_SHOWNORMAL);
    Begin(window, state, Operation::Inspect, true);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (!IsDialogMessageW(window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
  } catch (...) {
    if (state.worker.joinable()) state.worker.join();
    DestroyWindow(window); throw;
  }
  if (state.worker.joinable()) state.worker.join();
  return state.result;
}
} // namespace stfc::profiles
