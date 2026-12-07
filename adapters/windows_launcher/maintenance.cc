// Native presentation only. Live session identity, reservation, close and
// relaunch belong to the shared maintenance coordinator.
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/catalog.h"
#include "theme.h"
#include "layout.h"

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
constexpr int logical_width = 900, logical_height = 636;
constexpr int installation_path = 209;
constexpr int status_label = 210;

std::wstring Wide(std::string_view text) {
  if (text.empty())
    return {};
  const auto length =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
  if (!length)
    throw std::runtime_error("Session text is not valid UTF-8.");
  std::wstring result(length, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(),
                           length))
    throw std::runtime_error("Session text could not be displayed.");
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
  windows_ui::Theme theme;
  windows_ui::MaintenanceLayout layout{windows_ui::ClientSize{900, 636}};
  std::unique_ptr<MaintenanceCoordinator> coordinator;
  std::thread worker;
  std::mutex mutex;
  std::deque<Event> events;
  MaintenancePlan plan;
  WindowsMaintenanceResult result;
  // Only the UI thread reads these identities while reconciling row updates.
  std::vector<std::pair<std::uint32_t, std::uint64_t>> rendered;
  // Only the operation worker accesses these between joined operations.
  bool accepted = false, applied = false, finalized = false, accepted_failed = false;
  // Only the UI thread accesses these fields.
  bool busy = false, inspecting = false, preview_valid = false, close_after_inspect = false;
  bool terminal = false, restore = false, retry = false;
  bool ordinary_update_pending = false, ordinary_update_running = false;
};

void Present(HWND window) {
  ShowWindow(window, SW_SHOWNORMAL);
  // A DLL host may have inherited STARTF_USESHOWWINDOW/SW_HIDE. Windows uses
  // that startup value instead of the first ShowWindow request.
  if (!IsWindowVisible(window))
    ShowWindow(window, SW_SHOWNORMAL);
}

bool ConfirmedOrdinaryUpdate(const Window& state) {
  if (!state.preview_valid || !state.options.reopen_available || !state.options.confirmed_ordinary_update ||
      state.plan.sessions.size() != 1)
    return false;
  const auto& expected = *state.options.confirmed_ordinary_update;
  const auto& session = state.plan.sessions.front();
  return session.profile_id.empty() && session.phase == "running" && session.process_id == expected.process_id &&
         session.started == expected.started;
}

void Status(HWND window, const wchar_t* text) {
  const auto edit = GetDlgItem(window, status);
  if (!edit)
    return;
  SetWindowTextW(edit, text);
  // Always reserve the diagnostic's scroll rail; a long error may scroll inside
  // this slot, but it never adds height or moves the footer.
  ShowScrollBar(edit, SB_VERT, TRUE);
}
void Status(HWND window, const std::wstring& text) { Status(window, text.c_str()); }

void Layout(HWND window, Window& state) {
  using windows_ui::Font;
  const auto& layout = state.layout;
  const auto place = [&](int id, windows_ui::Box box, Font font = Font::Body) {
    state.theme.Place(GetDlgItem(window, id), box, font);
  };
  place(installation_path, layout.installation, Font::Small);
  place(summary, layout.summary, Font::Strong);
  place(sessions, layout.table);
  place(status_label, layout.status_label, Font::Small);
  place(status, layout.status);
  SetDlgItemTextW(window, status_label, layout.dense ? L"STATUS" : L"SESSION STATUS");
  place(progress, layout.progress);
  place(reopen, layout.reopen);
  place(refresh, layout.refresh, Font::Strong);
  place(cancel, layout.cancel, Font::Strong);
  place(confirm, layout.primary, Font::Strong);
  const auto list = GetDlgItem(window, sessions);
  // Count, text, progress and scroll-bar changes never auto-size a column.
  for (int column = 0; column != 5; ++column)
    SendMessageW(list, LVM_SETCOLUMNWIDTH, column, state.theme.Px(layout.columns[column]));
  state.theme.StyleList(list);
  ShowScrollBar(list, SB_VERT, TRUE);
  const auto header = reinterpret_cast<HWND>(SendMessageW(list, LVM_GETHEADER, 0, 0));
  state.theme.SetFont(header, Font::Small);
  // Header font changes otherwise defer their height calculation until the
  // first row arrives, shifting the loading table by a few pixels.
  RECT client{};
  GetClientRect(list, &client);
  client.right = state.theme.Px(layout.table.width) - GetSystemMetricsForDpi(SM_CXVSCROLL, state.theme.dpi);
  WINDOWPOS header_position{};
  HDLAYOUT header_layout{&client, &header_position};
  if (SendMessageW(header, HDM_LAYOUT, 0, reinterpret_cast<LPARAM>(&header_layout)))
    SetWindowPos(header, header_position.hwndInsertAfter, header_position.x, header_position.y, header_position.cx,
                 header_position.cy, header_position.flags | SWP_NOACTIVATE);
  ShowScrollBar(GetDlgItem(window, status), SB_VERT, TRUE);
}
void FitLayout(HWND window, Window& state) {
  state.layout = windows_ui::MaintenanceLayout(state.theme.AvailableClient(window));
  state.theme.SizeWindow(window, state.layout.width, state.layout.height);
}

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
  return std::any_of(plan.sessions.begin(), plan.sessions.end(),
                     [](const auto& session) { return session.phase == "needs-attention"; });
}
bool HasStoppedSessions(const MaintenancePlan& plan) {
  return std::any_of(plan.sessions.begin(), plan.sessions.end(),
                     [](const auto& session) { return session.phase == "stopped" || FailedRestart(session); });
}
std::wstring ProgressText(const MaintenancePlan& plan) {
  const auto total = plan.sessions.size();
  if (plan.phase == "closing") {
    const auto stopped = std::count_if(plan.sessions.begin(), plan.sessions.end(),
                                       [](const auto& session) { return session.phase == "stopped"; });
    return L"Closing sessions: " + std::to_wstring(stopped) + L" / " + std::to_wstring(total);
  }
  if (plan.phase == "restarting") {
    const auto started = std::count_if(plan.sessions.begin(), plan.sessions.end(), [](const auto& session) {
      return session.phase == "restarted" || session.phase == "ready" || session.phase == "started";
    });
    return L"Restarting sessions: " + std::to_wstring(started) + L" / " + std::to_wstring(total);
  }
  if (plan.phase == "applying" || plan.phase == "updating")
    return L"Installing the verified update…";
  return {};
}
std::wstring Phase(std::string_view phase) {
  if (phase == "preview" || phase == "running")
    return L"Running";
  if (phase == "closing")
    return L"Closing";
  if (phase == "stopped")
    return L"Stopped";
  if (phase == "restarting")
    return L"Restarting";
  if (phase == "restarted" || phase == "ready" || phase == "started")
    return L"Started";
  if (phase == "restart-failed" || phase == "restart_failed")
    return L"Restart failed";
  if (phase == "close-failed" || phase == "close_failed" || phase == "needs-attention")
    return L"Needs attention";
  return Wide(phase);
}
std::wstring Action(const Window& state) {
  if (state.retry)
    return L"Retry failed sessions";
  if (state.restore)
    return L"Reopen stopped sessions";
  const auto count = std::to_wstring(state.plan.sessions.size());
  return state.options.update ? L"Update and restart " + count : L"Restart " + count + L" sessions";
}

void RowText(HWND list, int row, int column, const std::wstring& text) {
  LVITEMW item{};
  item.iSubItem = column;
  item.pszText = const_cast<wchar_t*>(text.c_str());
  SendMessageW(list, LVM_SETITEMTEXTW, row, reinterpret_cast<LPARAM>(&item));
}
void Populate(HWND window, Window& state) {
  const auto list = GetDlgItem(window, sessions);
  const auto top = static_cast<int>(SendMessageW(list, LVM_GETTOPINDEX, 0, 0));
  const auto selected = static_cast<int>(SendMessageW(list, LVM_GETNEXTITEM, -1, LVNI_SELECTED));
  const auto focused = static_cast<int>(SendMessageW(list, LVM_GETNEXTITEM, -1, LVNI_FOCUSED));
  const auto identity = [&](int index) {
    return index >= 0 && static_cast<std::size_t>(index) < state.rendered.size()
               ? state.rendered[static_cast<std::size_t>(index)]
               : std::pair<std::uint32_t, std::uint64_t>{};
  };
  const auto selected_identity = identity(selected), focused_identity = identity(focused), top_identity = identity(top);
  RECT row_bounds{};
  row_bounds.left = LVIR_BOUNDS;
  const auto had_row = SendMessageW(list, LVM_GETITEMRECT, 0, reinterpret_cast<LPARAM>(&row_bounds)) != 0;
  const auto row_height = had_row ? row_bounds.bottom - row_bounds.top : 0;
  SendMessageW(list, WM_SETREDRAW, FALSE, 0);
  auto old_count = static_cast<int>(SendMessageW(list, LVM_GETITEMCOUNT, 0, 0));
  while (old_count > static_cast<int>(state.plan.sessions.size()))
    SendMessageW(list, LVM_DELETEITEM, --old_count, 0);
  std::vector<std::pair<std::uint32_t, std::uint64_t>> rendered;
  rendered.reserve(state.plan.sessions.size());
  int selected_row = -1, focused_row = -1, top_row = top;
  std::size_t ordinary = 0, changed = 0;
  for (std::size_t index = 0; index < state.plan.sessions.size(); ++index) {
    const auto& session = state.plan.sessions[index];
    if (session.profile_id.empty())
      ++ordinary;
    if (state.plan.phase == "restarting" || state.plan.phase == "restart-failed" || state.plan.phase == "complete") {
      if (session.phase == "ready" || session.phase == "started" || session.phase == "restarted" ||
          FailedRestart(session))
        ++changed;
    } else if (session.phase == "stopped" || session.phase == "close-failed")
      ++changed;
    auto label = Wide(session.label.empty() ? (session.profile_id.empty() ? "Ordinary login" : session.profile_id)
                                            : session.label);
    const auto row = static_cast<int>(index);
    if (row >= old_count) {
      LVITEMW item{};
      item.mask = LVIF_TEXT;
      item.iItem = row;
      item.pszText = label.data();
      SendMessageW(list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
    } else
      RowText(list, row, 0, label);
    RowText(list, row, 1, session.profile_id.empty() ? L"Ordinary" : L"Profile");
    RowText(list, row, 2,
            std::to_wstring(session.restarted_process_id ? session.restarted_process_id : session.process_id));
    RowText(list, row, 3, Phase(session.phase));
    RowText(list, row, 4, Wide(session.message));
    const auto key = std::pair{session.process_id, session.started};
    rendered.push_back(key);
    if (key == selected_identity)
      selected_row = row;
    if (key == focused_identity)
      focused_row = row;
    if (key == top_identity)
      top_row = row;
  }
  LVITEMW selection{};
  selection.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
  SendMessageW(list, LVM_SETITEMSTATE, -1, reinterpret_cast<LPARAM>(&selection));
  if (selected_row >= 0) {
    selection.stateMask = LVIS_SELECTED;
    selection.state = LVIS_SELECTED;
    SendMessageW(list, LVM_SETITEMSTATE, selected_row, reinterpret_cast<LPARAM>(&selection));
  }
  if (focused_row >= 0) {
    selection.stateMask = LVIS_FOCUSED;
    selection.state = LVIS_FOCUSED;
    SendMessageW(list, LVM_SETITEMSTATE, focused_row, reinterpret_cast<LPARAM>(&selection));
  }
  if (!rendered.empty() && row_height > 0) {
    top_row = std::clamp(top_row, 0, static_cast<int>(rendered.size()) - 1);
    const auto current_top = static_cast<int>(SendMessageW(list, LVM_GETTOPINDEX, 0, 0));
    if (current_top != top_row)
      SendMessageW(list, LVM_SCROLL, 0, (top_row - current_top) * row_height);
  }
  state.rendered = std::move(rendered);
  ShowScrollBar(list, SB_VERT, TRUE);
  SendMessageW(list, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(list, nullptr, TRUE);
  const auto count = state.plan.sessions.size();
  const auto text = std::to_wstring(count) + L" session" + (count == 1 ? L"" : L"s") + L" · " +
                    std::to_wstring(count - ordinary) + L" profile" + (count - ordinary == 1 ? L"" : L"s") + L" + " +
                    std::to_wstring(ordinary) + L" ordinary";
  SetDlgItemTextW(window, summary, text.c_str());
  SendDlgItemMessageW(window, progress, PBM_SETRANGE32, 0, std::max<std::size_t>(count, 1));
  SendDlgItemMessageW(window, progress, PBM_SETPOS, changed, 0);
  auto detail = ProgressText(state.plan);
  if (!state.plan.message.empty()) {
    if (!detail.empty())
      detail += L"\n";
    detail += Wide(state.plan.message);
  }
  if (!detail.empty())
    Status(window, detail);
}

void Controls(HWND window, Window& state) {
  if (state.options.update && !state.options.reopen_available)
    SendDlgItemMessageW(window, reopen, BM_SETCHECK, BST_UNCHECKED, 0);
  EnableWindow(GetDlgItem(window, reopen),
               state.options.update && state.options.reopen_available && !state.busy && !state.result.accepted &&
                   !state.terminal);
  EnableWindow(GetDlgItem(window, refresh), !state.busy && !state.result.accepted && !state.terminal);
  EnableWindow(GetDlgItem(window, cancel), !state.busy || state.inspecting);
  SetDlgItemTextW(window, cancel, state.result.accepted || state.terminal ? L"Close" : L"Cancel");
  bool enabled = !state.busy && state.preview_valid && !state.terminal && !state.result.completed &&
                 (!state.plan.sessions.empty() || state.options.update);
  if (!state.result.accepted && NeedsAttention(state.plan))
    enabled = false;
  if (state.result.accepted)
    enabled = enabled && (state.restore || state.retry);
  EnableWindow(GetDlgItem(window, confirm), enabled);
  std::wstring action = Action(state);
  if (!state.restore && !state.retry && state.options.update &&
      SendDlgItemMessageW(window, reopen, BM_GETCHECK, 0, 0) != BST_CHECKED)
    action = L"Close sessions and update";
  SetDlgItemTextW(window, confirm, action.c_str());
}

void Begin(HWND window, Window& state, Operation operation, bool reopen_sessions) {
  if (state.busy)
    return;
  if (state.worker.joinable())
    state.worker.join();
  state.busy = true;
  state.inspecting = operation == Operation::Inspect;
  Controls(window, state);
  Status(window, operation == Operation::Inspect ? L"Inspecting running sessions…"
                 : operation == Operation::Run   ? L"Checking the displayed session plan…"
                                                 : L"Reopening stopped sessions…");
  try {
    state.worker = std::thread([window, &state, operation, reopen_sessions] {
      Event finished;
      finished.inspection = operation == Operation::Inspect;
      MaintenancePlan last_reported;
      bool has_reported = false, continuation_lost = false;
      const auto report = [&](const MaintenancePlan& plan) {
        last_reported = plan;
        has_reported = true;
        Event event;
        event.plan = plan;
        Queue(window, state, std::move(event));
      };
      try {
        if (operation == Operation::Inspect) {
          if (state.coordinator)
            state.coordinator->Refresh();
          else
            state.coordinator = std::make_unique<MaintenanceCoordinator>(state.root, state.game);
          finished.inspected = true;
        } else if (operation == Operation::Run) {
          state.coordinator->SetReopen(reopen_sessions);
          state.coordinator->Reserve();
          state.accepted = true;
          try {
            if (state.options.accepted)
              state.options.accepted(state.coordinator->Plan(), reopen_sessions);
          } catch (...) {
            state.accepted_failed = true;
            throw;
          }
          state.coordinator->Close(report);
          if (state.options.update) {
            state.coordinator->WithStoppedInstallation(state.options.apply, report);
            state.applied = true;
            if (state.options.after_apply)
              state.options.after_apply(*state.coordinator, report);
            state.finalized = true;
          }
          if (reopen_sessions) {
            if (state.options.restart)
              state.options.restart(*state.coordinator, report, false);
            else
              state.coordinator->Restart(report);
          }
          finished.completed = !HasFailedRestarts(state.coordinator->Plan());
        } else {
          if (state.accepted_failed)
            throw std::runtime_error("The producer handoff failed. Close this window and start the game normally.");
          if (operation == Operation::Restore)
            state.coordinator->SelectStoppedForReopen();
          if (state.applied && !state.finalized && state.options.after_apply) {
            state.options.after_apply(*state.coordinator, report);
            state.finalized = true;
          }
          if (state.options.restart)
            state.options.restart(*state.coordinator, report, operation == Operation::Retry);
          else
            state.coordinator->Restart(report, operation == Operation::Retry);
          finished.completed = !HasFailedRestarts(state.coordinator->Plan());
        }
        if (finished.completed)
          state.coordinator->Release();
      } catch (const CatalogError& error) {
        finished.completed = false;
        finished.error = error.what();
        continuation_lost = error.Code() == "maintenance_continuation_lost";
        if (continuation_lost)
          state.accepted_failed = true;
      } catch (const std::exception& error) {
        finished.completed = false;
        finished.error = error.what();
      } catch (...) {
        finished.completed = false;
        finished.error = "The session operation could not finish. Check the session list before retrying.";
      }
      if (continuation_lost && has_reported)
        finished.plan = std::move(last_reported);
      else if (state.coordinator)
        finished.plan = state.coordinator->Plan();
      finished.accepted = state.accepted;
      finished.applied = state.applied;
      finished.terminal = state.accepted_failed;
      finished.finished = true;
      Queue(window, state, std::move(finished));
    });
  } catch (...) {
    state.busy = false;
    Controls(window, state);
    throw;
  }
}

LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    state = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }
  try {
    if (state && message == WM_PAINT) {
      const auto title = state->options.update ? L"Update your sessions" : L"Restart your sessions";
      const auto subtitle = state->options.update
                                ? L"One installation update. The same profiles when you return."
                                : L"Return to the sessions you have open. Other profiles stay closed.";
      const auto& layout = state->layout;
      state->theme.Paint(window, {layout.cards[0], layout.cards[1]}, layout.footer, state->options.appearance, title,
                         subtitle, L"SESSION CONTROL", {}, layout.compact);
      return 0;
    }
    if (state && message == WM_ERASEBKGND)
      return 1;
    if (state && message == WM_DRAWITEM &&
        state->theme.DrawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(lparam), confirm))
      return TRUE;
    if (state) {
      const auto color = state->theme.Colors(message, wparam, lparam);
      if (color)
        return color;
    }
    if (state && message == WM_DPICHANGED) {
      state->theme.DpiChanged(window, wparam, lparam);
      FitLayout(window, *state);
      Layout(window, *state);
      InvalidateRect(window, nullptr, TRUE);
      return 0;
    }
    if (state && (message == WM_SETTINGCHANGE || message == WM_THEMECHANGED)) {
      windows_ui::RequireUsableClient(
          state->theme.AvailableClient(window, GetDpiForWindow(window), state->theme.WorkArea(window)));
      state->theme.Attach(window);
      FitLayout(window, *state);
      Layout(window, *state);
      RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
      return 0;
    }
    if (state && message == WM_WINDOWPOSCHANGED && GetDlgItem(window, confirm) &&
        GetDpiForWindow(window) == state->theme.dpi && state->theme.WorkAreaChanged(window)) {
      FitLayout(window, *state);
      Layout(window, *state);
      InvalidateRect(window, nullptr, TRUE);
    }
    if (state && message == DM_GETDEFID)
      return MAKELRESULT(confirm, DC_HASDEFID);
    if (state && message == WM_NOTIFY) {
      const auto header = reinterpret_cast<const NMHDR*>(lparam);
      if (header->code == HDN_BEGINTRACKW || header->code == HDN_BEGINTRACKA || header->code == HDN_DIVIDERDBLCLICKW ||
          header->code == HDN_DIVIDERDBLCLICKA)
        return TRUE;
    }
    if (state && message == event_ready) {
      std::deque<Event> events;
      {
        std::lock_guard lock(state->mutex);
        events.swap(state->events);
      }
      for (auto& event : events) {
        bool initial_ordinary_inspection = false, automatic_finished = false;
        state->plan = std::move(event.plan);
        if (event.finished) {
          if (state->worker.joinable())
            state->worker.join();
          state->busy = false;
          state->inspecting = false;
          if (event.inspection)
            initial_ordinary_inspection = std::exchange(state->ordinary_update_pending, false);
          else
            automatic_finished = std::exchange(state->ordinary_update_running, false);
          if (event.inspection)
            state->preview_valid = event.inspected;
          state->result.accepted = event.accepted;
          state->result.applied = event.applied;
          state->result.completed = event.completed;
          state->result.error = std::move(event.error);
          state->theme.Error(GetDlgItem(window, status), !state->result.error.empty());
          state->result.plan = state->plan;
          state->terminal = event.terminal;
          if (!event.inspection && !event.accepted && !state->result.error.empty())
            state->preview_valid = false;
          state->retry = !event.terminal && HasFailedRestarts(state->plan);
          state->restore =
              !event.terminal && !state->retry && event.accepted && !event.completed &&
              (!event.applied || state->options.reopen_available) && HasStoppedSessions(state->plan);
        }
        Populate(window, *state);
        if (event.finished) {
          if (!state->result.error.empty())
            Status(window, Wide(state->result.error));
          else if (state->result.completed) {
            std::wstring detail =
                state->options.update && state->result.applied
                    ? L"The update is installed. The session results are shown above."
                : state->options.update
                    ? L"The update was not installed. Stopped sessions were reopened; see the results above."
                    : L"The session restart is complete. Results are shown above.";
            if (!state->plan.message.empty())
              detail += L"\n" + Wide(state->plan.message);
            Status(window, detail);
          } else if (!state->result.accepted) {
            Status(
                window,
                NeedsAttention(state->plan)
                    ? L"Some sessions need attention. Close those sessions manually, then Refresh before continuing."
                    : L"Only the listed running sessions will close. Saved profiles that are not running stay closed.");
            if (state->options.update && !state->options.reopen_available && !NeedsAttention(state->plan))
              Status(window, L"Only the listed sessions will close. After updating, start the game normally to reopen them.");
          }
          Controls(window, *state);
          if ((state->close_after_inspect && !state->result.accepted) ||
              (automatic_finished && state->result.accepted && state->result.applied && state->result.completed &&
               state->result.error.empty() && !state->terminal)) {
            DestroyWindow(window);
            return 0;
          }
          if (initial_ordinary_inspection && ConfirmedOrdinaryUpdate(*state)) {
            state->ordinary_update_running = true;
            try {
              Begin(window, *state, Operation::Run, state->options.reopen_available);
            } catch (...) {
              state->ordinary_update_running = false;
              Present(window);
              throw;
            }
          }
          if (initial_ordinary_inspection || automatic_finished)
            Present(window);
        }
      }
      return 0;
    }
    if (state && message == WM_COMMAND) {
      const auto id = LOWORD(wparam);
      if (id == cancel || id == IDCANCEL) {
        SendMessageW(window, WM_CLOSE, 0, 0);
        return 0;
      }
      if (state->busy)
        return 0;
      if (id == reopen) {
        Controls(window, *state);
        return 0;
      }
      if (id == refresh && !state->result.accepted && !state->terminal)
        Begin(window, *state, Operation::Inspect, true);
      if (id == confirm && !state->terminal && !state->result.completed) {
        if (!state->preview_valid || !IsWindowEnabled(GetDlgItem(window, confirm)))
          return 0;
        const auto operation = state->retry ? Operation::Retry : state->restore ? Operation::Restore : Operation::Run;
        if (operation == Operation::Run && state->result.accepted)
          return 0;
        const bool selected = (!state->options.update || state->options.reopen_available) &&
                              SendDlgItemMessageW(window, reopen, BM_GETCHECK, 0, 0) == BST_CHECKED;
        Begin(window, *state, operation, selected);
      }
      return 0;
    }
    if (state && message == WM_CLOSE) {
      if (state->busy) {
        if (state->inspecting)
          state->close_after_inspect = true;
        Status(window, L"Please wait for the current operation to finish before closing.");
        return 0;
      }
      DestroyWindow(window);
      return 0;
    }
    if (message == WM_DESTROY) {
      PostQuitMessage(0);
      return 0;
    }
  } catch (const std::exception& error) {
    Status(window, Wide(error.what()));
  } catch (...) {
    Status(window, L"The session window could not complete the operation.");
  }
  return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace

WindowsMaintenanceResult ShowWindowsMaintenance(const std::filesystem::path& root,
                                                const std::filesystem::path& game_directory,
                                                const WindowsMaintenanceOptions& options) {
  if (!root.is_absolute() || !game_directory.is_absolute())
    throw std::invalid_argument("Session maintenance requires an explicit catalog and installation.");
  if (options.update && (!options.apply || !options.restart))
    throw std::invalid_argument("An update requires verified apply and new-host restart operations.");
  if (options.confirmed_ordinary_update &&
      (!options.update || !options.accepted || !options.confirmed_ordinary_update->process_id ||
       !options.confirmed_ordinary_update->started))
    throw std::invalid_argument("A confirmed ordinary update requires its initiating identity and producer callbacks.");
  INITCOMMONCONTROLSEX common{sizeof(common), ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS};
  if (!InitCommonControlsEx(&common))
    throw std::runtime_error("The session window controls could not start.");
  windows_ui::ThreadDpiScope dpi_scope;
  Window state;
  state.root = root;
  state.game = game_directory;
  state.options = options;
  state.ordinary_update_pending = options.confirmed_ordinary_update.has_value();
  if (!options.appearance.app_user_model_id.empty())
    (void)SetCurrentProcessExplicitAppUserModelID(options.appearance.app_user_model_id.c_str());
  const auto icon = [&](int x, int y) -> HICON {
    if (!options.appearance.icon_module || options.appearance.icon_resource <= 0)
      return nullptr;
    return static_cast<HICON>(LoadImageW(options.appearance.icon_module,
                                         MAKEINTRESOURCEW(options.appearance.icon_resource), IMAGE_ICON, x, y,
                                         LR_SHARED));
  };
  const auto large_icon = icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  const auto small_icon = icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  WNDCLASSW type{};
  type.lpfnWndProc = Procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.hIcon = large_icon;
  type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  type.hbrBackground = nullptr;
  type.lpszClassName = L"STFCProfilesMaintenanceV1";
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    throw std::runtime_error("The session window could not be registered.");
  constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  auto bounds = state.theme.Rect({0, 0, logical_width, logical_height});
  AdjustWindowRectExForDpi(&bounds, style, FALSE, WS_EX_APPWINDOW, state.theme.dpi);
  auto title = options.update ? std::wstring{L"Update STFC Mod"} : std::wstring{L"Restart STFC sessions"};
  if (options.update && !options.target_label.empty())
    title += L" · " + Wide(options.target_label);
  const auto window =
      CreateWindowExW(WS_EX_APPWINDOW, type.lpszClassName, title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                      bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr, nullptr, type.hInstance, &state);
  if (!window)
    throw std::runtime_error("The session window could not open.");
  if (large_icon)
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large_icon));
  if (small_icon)
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
  try {
    state.theme.Attach(window);
    FitLayout(window, state);
    using windows_ui::Font;
    auto& theme = state.theme;
    theme.Control(window, L"STATIC", L"Inspecting running sessions…", summary, SS_NOPREFIX, {44, 158, 812, 22},
                  Font::Strong);
    const auto list = theme.Control(window, WC_LISTVIEWW, L"", sessions,
                                    WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER,
                                    {40, 192, 820, 176});
    SendMessageW(list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    const wchar_t* labels[] = {L"Session", L"Type", L"PID", L"Status", L"Details"};
    for (int index = 0; index != 5; ++index) {
      LVCOLUMNW column{};
      column.mask = LVCF_TEXT;
      column.pszText = const_cast<wchar_t*>(labels[index]);
      SendMessageW(list, LVM_INSERTCOLUMNW, index, reinterpret_cast<LPARAM>(&column));
    }
    const auto header = reinterpret_cast<HWND>(SendMessageW(list, LVM_GETHEADER, 0, 0));
    SetWindowLongPtrW(header, GWL_STYLE, GetWindowLongPtrW(header, GWL_STYLE) | HDS_NOSIZING);
    theme.Muted(theme.Control(window, L"STATIC", L"SESSION STATUS", status_label, SS_NOPREFIX, {44, 412, 812, 18},
                              Font::Small));
    theme.Control(window, L"EDIT", L"", status,
                  ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | ES_NOHIDESEL | WS_VSCROLL | WS_TABSTOP,
                  {44, 436, 812, 36});
    const auto bar = theme.Control(window, PROGRESS_CLASSW, L"", progress, PBS_SMOOTH, {24, 504, 852, 6});
    SetWindowTheme(bar, L"", L"");
    SendMessageW(bar, PBM_SETBARCOLOR, 0, theme.accent);
    SendMessageW(bar, PBM_SETBKCOLOR, 0, theme.border);
    theme.Control(window, L"BUTTON", L"Reopen these sessions after updating", reopen, BS_AUTOCHECKBOX | WS_TABSTOP,
                  {24, 524, 500, 22}, Font::Body, false);
    if (!options.update)
      SetDlgItemTextW(window, reopen, L"Reopen these running sessions");
    else if (!options.reopen_available)
      SetDlgItemTextW(window, reopen, L"Reopen unavailable for this version");
    SendDlgItemMessageW(window, reopen, BM_SETCHECK,
                       options.update && !options.reopen_available ? BST_UNCHECKED : BST_CHECKED, 0);
    if (!options.update || !options.reopen_available)
      EnableWindow(GetDlgItem(window, reopen), FALSE);
    theme.Control(window, L"BUTTON", L"Refresh", refresh, BS_OWNERDRAW | WS_TABSTOP, {24, 568, 112, 40}, Font::Strong);
    theme.Control(window, L"BUTTON", L"Cancel", cancel, BS_OWNERDRAW | WS_TABSTOP, {498, 568, 116, 40}, Font::Strong);
    theme.Control(window, L"BUTTON", L"Checking…", confirm, BS_OWNERDRAW | WS_TABSTOP, {630, 564, 246, 48},
                  Font::Strong);
    theme.Muted(theme.Control(window, L"EDIT", game_directory.c_str(), installation_path,
                              ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, state.layout.installation, Font::Small));
    Layout(window, state);
    if (!state.ordinary_update_pending)
      Present(window);
    Begin(window, state, Operation::Inspect, true);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (!IsDialogMessageW(window, &message)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
    }
  } catch (...) {
    if (state.worker.joinable())
      state.worker.join();
    DestroyWindow(window);
    throw;
  }
  if (state.worker.joinable())
    state.worker.join();
  return state.result;
}
} // namespace stfc::profiles
