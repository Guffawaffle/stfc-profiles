// Native presentation only. Live session identity, reservation, close and
// relaunch belong to the shared maintenance coordinator.
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/catalog.h"
#include "theme.h"
#include "layout.h"

#include <Windows.h>
#include <commctrl.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shobjidl.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace stfc::profiles {
namespace {
constexpr UINT event_ready = WM_APP + 43;
constexpr ULONG_PTR reveal_protocol = 0x53504d31; // SPM1: presentation only.
constexpr wchar_t maintenance_class[] = L"STFCProfilesMaintenanceV1";
constexpr wchar_t presentation_property[] = L"STFCProfilesMaintenancePresentationV1";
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
  std::unique_ptr<WindowsMaintenancePresentation> presentation;
  // Only the UI thread reads these identities while reconciling row updates.
  std::vector<std::pair<std::uint32_t, std::uint64_t>> rendered;
  // Only the operation worker accesses these between joined operations.
  bool accepted = false, applied = false, finalized = false, accepted_failed = false;
  // Only the UI thread accesses these fields.
  bool busy = false, inspecting = false, preview_valid = false, close_after_inspect = false;
  bool terminal = false, restore = false, retry = false;
  bool ordinary_update_pending = false, ordinary_update_running = false;
};

struct NativeHandle {
  HANDLE value = nullptr;
  explicit NativeHandle(HANDLE handle = nullptr) : value(handle) {}
  NativeHandle(const NativeHandle&) = delete;
  NativeHandle& operator=(const NativeHandle&) = delete;
  ~NativeHandle() {
    if (value)
      CloseHandle(value);
  }
};

// Presentation needs only an existing physical directory, including when the
// Profiles catalog or installed runtime needs repair. Retain its namespace and
// use the same volume/file-ID SHA-256 representation as catalog.cc.
struct PresentationDirectory {
  std::vector<std::unique_ptr<NativeHandle>> pins;
  std::string identity;
  explicit PresentationDirectory(const std::filesystem::path& requested) {
    namespace fs = std::filesystem;
    if (!requested.is_absolute() || requested.native().find(wchar_t{}) != requested.native().npos)
      throw std::invalid_argument("Choose an absolute maintenance installation directory.");
    auto supplied = requested.lexically_normal();
    while (supplied != supplied.root_path() && supplied.filename().empty())
      supplied = supplied.parent_path();
    supplied.make_preferred();
    auto directory = fs::canonical(requested);
    directory.make_preferred();
    if (CompareStringOrdinal(supplied.c_str(), -1, directory.c_str(), -1, TRUE) != CSTR_EQUAL)
      throw std::runtime_error("Select the maintenance installation's canonical directory.");
    std::vector<fs::path> ancestors;
    for (auto path = directory;; path = path.parent_path()) {
      ancestors.push_back(path);
      if (path == path.root_path() || path == path.parent_path())
        break;
    }
    std::reverse(ancestors.begin(), ancestors.end());
    for (const auto& path : ancestors) {
      const auto handle = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (handle == INVALID_HANDLE_VALUE)
        throw std::runtime_error("The maintenance installation namespace could not be retained.");
      auto pin = std::make_unique<NativeHandle>(handle);
      FILE_ATTRIBUTE_TAG_INFO attributes{};
      if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
          !(attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
          (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("The maintenance installation namespace changed or is redirected.");
      pins.push_back(std::move(pin));
    }
    FILE_ID_INFO observed{};
    if (!GetFileInformationByHandleEx(pins.back()->value, FileIdInfo, &observed, sizeof(observed)))
      throw std::runtime_error("The maintenance installation's physical identity is unavailable.");
    std::array<unsigned char, 24> fingerprint{};
    std::memcpy(fingerprint.data(), &observed.VolumeSerialNumber, sizeof(observed.VolumeSerialNumber));
    std::memcpy(fingerprint.data() + sizeof(observed.VolumeSerialNumber), observed.FileId.Identifier, 16);
    std::array<unsigned char, 32> digest{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
      throw std::runtime_error("The maintenance installation identity could not be verified.");
    const auto hashed = BCryptHash(algorithm, nullptr, 0, fingerprint.data(), static_cast<ULONG>(fingerprint.size()),
                                   digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (hashed < 0)
      throw std::runtime_error("The maintenance installation identity could not be verified.");
    constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : digest) {
      identity += hex[byte >> 4];
      identity += hex[byte & 15];
    }
  }
};

std::uint64_t ProcessStarted(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user))
    return 0;
  return (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

std::vector<unsigned char> ProcessUser(HANDLE process) {
  NativeHandle token;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token.value))
    return {};
  DWORD bytes = 0;
  GetTokenInformation(token.value, TokenUser, nullptr, 0, &bytes);
  if (!bytes || bytes > 65536)
    return {};
  std::vector<unsigned char> result(bytes);
  if (!GetTokenInformation(token.value, TokenUser, result.data(), bytes, &bytes))
    return {};
  return result;
}

bool SameUser(HANDLE process) {
  const auto caller = ProcessUser(GetCurrentProcess()), target = ProcessUser(process);
  return !caller.empty() && !target.empty() &&
         EqualSid(reinterpret_cast<const TOKEN_USER*>(caller.data())->User.Sid,
                  reinterpret_cast<const TOKEN_USER*>(target.data())->User.Sid);
}

struct RevealRequest {
  DWORD process_id = 0;
  DWORD version = 1;
  std::uint64_t started = 0;
  char physical_identity[64]{};
  char kind[32]{};
};
static_assert(sizeof(RevealRequest) == 112);

void Layout(HWND window, Window& state);
void FitLayout(HWND window, Window& state);

struct RevealSearch {
  std::string physical_identity;
  std::string kind;
  std::uint32_t expected_pid = 0;
  std::uint64_t expected_started = 0;
  bool shown = false;
};

BOOL CALLBACK RevealWindow(HWND window, LPARAM parameter) {
  auto& search = *reinterpret_cast<RevealSearch*>(parameter);
  try {
    if (!GetPropW(window, presentation_property))
      return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || (search.expected_pid && pid != search.expected_pid))
      return TRUE;
    NativeHandle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid)};
    if (!process.value || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT || !SameUser(process.value))
      return TRUE;
    const auto started = ProcessStarted(process.value);
    if (!started || (search.expected_started && started != search.expected_started))
      return TRUE;
    RevealRequest request;
    request.process_id = pid;
    request.started = started;
    std::memcpy(request.physical_identity, search.physical_identity.data(), search.physical_identity.size());
    std::memcpy(request.kind, search.kind.data(), search.kind.size());
    COPYDATASTRUCT data{reveal_protocol, sizeof(request), &request};
    DWORD checked_pid = 0;
    GetWindowThreadProcessId(window, &checked_pid);
    if (checked_pid != pid || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT)
      return TRUE;
    DWORD_PTR reply = 0;
    if (SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &reply) && reply == reveal_protocol) {
      search.shown = true;
      return FALSE;
    }
  } catch (...) {
    // Discovery/reveal failures cannot authorize or interfere with maintenance.
  }
  return TRUE;
}

bool ViewKind(std::string_view kind) {
  return !kind.empty() && kind.size() <= 31 &&
         kind.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos;
}

bool Reveal(const std::string& identity, std::string_view kind,
            std::uint32_t expected_pid = 0, std::uint64_t expected_started = 0) {
  if (identity.size() != 64 || identity.find_first_not_of("0123456789abcdef") != std::string::npos)
    return false;
  RevealSearch search{identity, std::string(kind), expected_pid, expected_started};
  EnumWindows(RevealWindow, reinterpret_cast<LPARAM>(&search));
  return search.shown;
}

// Win32 mutexes are recursive for their owning thread. Before a new view has
// attached its window there is no reveal endpoint, so track that thread's held
// names as well; reentrant construction must not acquire the same gate twice.
thread_local std::set<std::wstring> owned_view_gates;
struct ViewGate {
  NativeHandle mutex;
  std::wstring name;
  bool owned = false, registered = false;
  ViewGate(const std::string& identity, std::string_view kind) {
    const auto user = ProcessUser(GetCurrentProcess());
    PWSTR sid = nullptr;
    if (user.empty() ||
        !ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid, &sid))
      throw std::runtime_error("The maintenance window owner could not be identified.");
    name = L"Local\\STFCProfilesMaintenanceViewV1-" + std::wstring(sid) + L"-" + Wide(identity) + L"-" + Wide(kind);
    LocalFree(sid);
    registered = owned_view_gates.insert(name).second;
    if (!registered)
      return;
    try {
      mutex.value = CreateMutexW(nullptr, FALSE, name.c_str());
      if (!mutex.value)
        throw std::runtime_error("The maintenance window reservation could not be inspected.");
      const auto result = WaitForSingleObject(mutex.value, 0);
      owned = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
      if (!owned && result != WAIT_TIMEOUT)
        throw std::runtime_error("The maintenance window reservation could not be verified.");
      if (!owned) {
        owned_view_gates.erase(name);
        registered = false;
      }
    } catch (...) {
      owned_view_gates.erase(name);
      registered = false;
      throw;
    }
  }
  ~ViewGate() {
    if (owned)
      ReleaseMutex(mutex.value);
    if (registered)
      owned_view_gates.erase(name);
  }
};

bool PresentWindow(HWND window, bool recover, const std::function<void()>& refit) {
  ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOWNORMAL);
  // A DLL host may have inherited STARTF_USESHOWWINDOW/SW_HIDE. Windows uses
  // that startup value instead of the first ShowWindow request.
  if (!IsWindowVisible(window))
    ShowWindow(window, SW_SHOWNORMAL);
  if (recover) {
    if (refit)
      refit();
    MONITORINFO monitor{sizeof(monitor)};
    RECT current{};
    if (!GetWindowRect(window, &current) ||
        !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
      return false;
    const auto& work = monitor.rcWork;
    const int width = std::min(current.right - current.left, work.right - work.left);
    const int height = std::min(current.bottom - current.top, work.bottom - work.top);
    SetWindowPos(window, nullptr, std::clamp(current.left, work.left, work.right - width),
                 std::clamp(current.top, work.top, work.bottom - height), width, height,
                 SWP_NOACTIVATE | SWP_NOZORDER);
    SetForegroundWindow(window); // Windows may deny focus stealing; visibility still matters.
    FLASHWINFO flash{sizeof(flash), window, FLASHW_TRAY, 2, 0};
    FlashWindowEx(&flash);
  }
  return IsWindowVisible(window) && !IsIconic(window);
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
    if (state && state->presentation) {
      LRESULT result = 0;
      if (state->presentation->HandleMessage(window, message, wparam, lparam, result))
        return result;
    }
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
              state->presentation->Present();
              throw;
            }
          }
          if (initial_ordinary_inspection || automatic_finished)
            state->presentation->Present();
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

struct WindowsMaintenancePresentation::Impl {
  std::unique_ptr<PresentationDirectory> observation;
  std::unique_ptr<ViewGate> gate, alias_gate;
  std::string kind, alias;
  HWND window = nullptr;
  DWORD thread = GetCurrentThreadId();
  bool existing = false, reported = false;
  std::function<void()> refit, presented, alias_reveal;
  bool Show(bool recover, bool via_alias = false) {
    if (via_alias && alias_reveal)
      alias_reveal();
    if (!window || GetCurrentThreadId() != thread || !PresentWindow(window, recover, refit))
      return false;
    if (!reported) {
      reported = true;
      if (presented)
        presented();
    }
    return true;
  }
};

WindowsMaintenancePresentation::WindowsMaintenancePresentation(const std::filesystem::path& game_directory,
                                                               std::string_view kind, std::string_view reveal_alias)
    : impl_(std::make_unique<Impl>()) {
  if (!ViewKind(kind) || (!reveal_alias.empty() && (!ViewKind(reveal_alias) || reveal_alias == kind)) ||
      !game_directory.is_absolute())
    throw std::invalid_argument("A maintenance view needs an explicit installation and a supported view kind.");
  impl_->kind = kind;
  impl_->alias = reveal_alias;
  impl_->observation = std::make_unique<PresentationDirectory>(game_directory);
  const auto& physical_identity = impl_->observation->identity;
  if (Reveal(physical_identity, kind)) {
    impl_->existing = true;
    return;
  }
  impl_->gate = std::make_unique<ViewGate>(physical_identity, kind);
  if (!impl_->gate->owned) {
    for (int attempt = 0; attempt != 20; ++attempt) {
      if (Reveal(physical_identity, kind)) {
        impl_->existing = true;
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    throw std::runtime_error("Another maintenance window is starting or is not responding. No new operation was started.");
  }
  impl_->existing = Reveal(physical_identity, kind);
  if (!impl_->existing && !reveal_alias.empty()) {
    if (Reveal(physical_identity, reveal_alias)) {
      impl_->existing = true;
      return;
    }
    impl_->alias_gate = std::make_unique<ViewGate>(physical_identity, reveal_alias);
    if (!impl_->alias_gate->owned) {
      for (int attempt = 0; attempt != 20; ++attempt) {
        if (Reveal(physical_identity, reveal_alias)) {
          impl_->existing = true;
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      throw std::runtime_error("Another maintenance window is starting or is not responding. No new operation was started.");
    }
    impl_->existing = Reveal(physical_identity, reveal_alias);
  }
}

WindowsMaintenancePresentation::~WindowsMaintenancePresentation() {
  if (impl_->window && GetPropW(impl_->window, presentation_property) == reinterpret_cast<HANDLE>(impl_.get()))
    RemovePropW(impl_->window, presentation_property);
}

bool WindowsMaintenancePresentation::Existing() const noexcept { return impl_->existing; }

void WindowsMaintenancePresentation::Attach(HWND window, std::function<void()> refit,
                                            std::function<void()> presented, std::function<void()> alias_reveal) {
  DWORD pid = 0;
  const auto thread = GetWindowThreadProcessId(window, &pid);
  if (impl_->existing || impl_->window || !window || GetCurrentThreadId() != impl_->thread ||
      thread != impl_->thread || pid != GetCurrentProcessId() || GetPropW(window, presentation_property))
    throw std::invalid_argument("The maintenance view must attach its own new UI-thread window exactly once.");
  impl_->refit = std::move(refit);
  impl_->presented = std::move(presented);
  impl_->alias_reveal = std::move(alias_reveal);
  if (!SetPropW(window, presentation_property, reinterpret_cast<HANDLE>(impl_.get())))
    throw std::runtime_error("The maintenance view's reveal endpoint could not be registered.");
  impl_->window = window;
}

bool WindowsMaintenancePresentation::HandleMessage(HWND window, UINT message, WPARAM, LPARAM lparam,
                                                    LRESULT& result) {
  if (impl_->window != window || GetCurrentThreadId() != impl_->thread)
    return false;
  if (message == WM_NCDESTROY) {
    if (GetPropW(window, presentation_property) == reinterpret_cast<HANDLE>(impl_.get()))
      RemovePropW(window, presentation_property);
    impl_->window = nullptr;
    return false;
  }
  if (message != WM_COPYDATA)
    return false;
  const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
  if (!data || data->dwData != reveal_protocol)
    return false;
  result = 0;
  if (data->cbData != sizeof(RevealRequest) || !data->lpData)
    return true;
  RevealRequest request;
  std::memcpy(&request, data->lpData, sizeof(request));
  const bool via_alias = !impl_->alias.empty() && request.kind[31] == 0 &&
                         std::string_view(request.kind) == impl_->alias;
  if (request.version == 1 && request.process_id == GetCurrentProcessId() &&
      request.started == ProcessStarted(GetCurrentProcess()) && request.kind[31] == 0 &&
      (std::string_view(request.kind) == impl_->kind || via_alias) &&
      std::string_view(request.physical_identity, 64) == impl_->observation->identity && impl_->Show(true, via_alias))
    result = reveal_protocol;
  return true;
}

bool WindowsMaintenancePresentation::Present() { return impl_->Show(false); }

bool ShowExistingWindowsMaintenanceView(const std::filesystem::path& game_directory, std::string_view kind,
                                        std::uint32_t expected_pid, std::uint64_t expected_started) {
  if (!game_directory.is_absolute() || !ViewKind(kind) || (expected_pid == 0) != (expected_started == 0))
    return false;
  try {
    PresentationDirectory observation(game_directory);
    return Reveal(observation.identity, kind, expected_pid, expected_started);
  } catch (...) {
    return false;
  }
}

bool ShowExistingWindowsMaintenance(const std::filesystem::path& game_directory,
                                    std::uint32_t expected_pid, std::uint64_t expected_started) {
  return ShowExistingWindowsMaintenanceView(game_directory, "sessions", expected_pid, expected_started);
}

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
  state.presentation = std::make_unique<WindowsMaintenancePresentation>(game_directory, "sessions");
  if (state.presentation->Existing())
    return WindowsMaintenanceResult{.existing = true};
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
  type.lpszClassName = maintenance_class;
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
    state.presentation->Attach(window, [&] { FitLayout(window, state); Layout(window, state); }, options.presented);
    if (!state.ordinary_update_pending)
      state.presentation->Present();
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
