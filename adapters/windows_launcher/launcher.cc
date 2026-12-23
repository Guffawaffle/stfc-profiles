// Native presentation only. Catalog, launch dispatch and status belong to the shared core.
#include "stfc_profiles/windows_launcher.h"
#include "stfc_profiles/catalog.h"
#include "stfc_profiles/maintenance.h"
#include "theme.h"
#include "layout.h"
#include "panel.h"
#include "picker.h"
#include "profile_confirmation.h"
#include <Windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <nlohmann/json.hpp>
#include <algorithm>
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
constexpr UINT reconcile = WM_APP + 42;
constexpr UINT panel_changed = WM_APP + 43;
constexpr UINT reveal_mod = WM_APP + 44;
constexpr UINT_PTR observation_timer = 1;
enum Control {
  profiles = 101,
  name,
  play,
  create,
  rename,
  refresh,
  status,
  profiles_label,
  name_label,
  progress,
  status_label,
  installation,
  profiles_tab,
  mod_tab,
  repair,
  active_view,
  archived_view,
  open_folder,
  archive_profile,
  restore_profile,
  delete_profile,
  archive_hint
};
using windows_ui::Font;
std::wstring Wide(std::string_view value) {
  if (value.empty())
    return {};
  const auto size =
      MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
  if (!size)
    throw std::runtime_error("Profile text is not valid UTF-8.");
  std::wstring result(size, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size);
  return result;
}
std::string Utf8(std::wstring_view value) {
  if (value.empty())
    return {};
  const auto size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                                        nullptr, 0, nullptr, nullptr);
  if (!size)
    throw std::runtime_error("Profile text could not be read.");
  std::string result(size, '\0');
  WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size,
                      nullptr, nullptr);
  return result;
}
std::string PathText(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}
Json Call(Json request) {
  request["apiVersion"] = 2;
  auto result = Json::parse(ExecuteCatalogRequest(request.dump()));
  if (!result.value("ok", false))
    throw std::runtime_error(result.at("error").at("message").get<std::string>());
  return result;
}
void OpenInExplorer(const std::filesystem::path& directory) {
  const auto attributes = GetFileAttributesW(directory.c_str());
  if (!directory.is_absolute() || attributes == INVALID_FILE_ATTRIBUTES ||
      !(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
    throw std::runtime_error("The profile folder is unavailable. Refresh and try again.");
  // Shell extensions can require an STA. This short-lived worker must wait
  // for shell dispatch before exiting, and never interpret a command string.
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
    throw std::runtime_error("Could not connect to File Explorer.");
  SHELLEXECUTEINFOW open{sizeof(open)};
  open.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC | SEE_MASK_CLASSNAME;
  open.lpClass = L"Folder";
  open.lpVerb = L"open";
  open.lpFile = directory.c_str();
  open.nShow = SW_SHOWNORMAL;
  const auto opened = ShellExecuteExW(&open);
  CoUninitialize();
  if (!opened)
    throw std::runtime_error("Could not open the profile folder in File Explorer. " + PathText(directory));
}
struct Window {
  windows_ui::Theme theme;
  windows_ui::PickerLayout layout{windows_ui::ClientSize{620, 566}};
  WindowsLauncherAppearance appearance;
  std::filesystem::path game;
  std::function<std::unique_ptr<LauncherAdmission>()> admit;
  Json entries = Json::array(), issues = Json::array(), reply, observation_reply, deferred_reply, pending_request;
  std::string error, selection, last_active, completed_selection, notice;
  windows_ui::FolderOpener open = nullptr;
  bool archived = false, completed_archived = false;
  std::thread worker;
  bool busy = false, observing = false, observe_again = false, ready = false, status_error = false;
  std::unique_ptr<WindowsMaintenancePanelOptions> maintenance;
  std::unique_ptr<windows_ui::MaintenancePanel> panel;
  std::unique_ptr<WindowsMaintenancePresentation> presentation;
  bool mod_selected = false, close_requested = false, presentation_registered = false, pending_mod_reveal = false;
  bool profile_dialog = false;
};
// A shortcut can reach the owner through the dialog's nested message loop.
// Keep Play selected until cancellation or the resulting catalog operation finishes.
struct ProfileDialog {
  HWND window;
  Window& state;
  ProfileDialog(HWND owner, Window& picker) : window(owner), state(picker) { state.profile_dialog = true; }
  ~ProfileDialog() {
    state.profile_dialog = false;
    if (!state.busy && std::exchange(state.pending_mod_reveal, false))
      PostMessageW(window, reveal_mod, 0, 0);
  }
};
int PageOffset(const Window& state) { return state.maintenance ? 36 : 0; }
bool ProfileInput(const Window& state) { return !state.mod_selected && (!state.panel || !state.panel->Busy()); }
void SyncPages(HWND window, Window& state);
void SelectMod(HWND window, Window& state, bool reveal = false);
const Json* Selected(HWND window, const Window& state) {
  const auto index = SendDlgItemMessageW(window, profiles, CB_GETCURSEL, 0, 0);
  if (index == CB_ERR || static_cast<std::size_t>(index) >= state.entries.size())
    return nullptr;
  const auto& entry = state.entries[static_cast<std::size_t>(index)];
  return entry.at("id") == state.selection ? &entry : nullptr;
}
bool Named(const Json* entry, bool archived) {
  return entry && entry->at("kind") == "isolated" && entry->at("state") == (archived ? "archived" : "active");
}
void FolderLabel(HWND window, const Window& state, bool named) {
  SetDlgItemTextW(window, open_folder, state.layout.dense ? (named ? L"Open folder" : L"All folders")
                                                        : (named ? L"Open profile folder" : L"Open Profiles folder"));
}
void Layout(HWND window, Window& state) {
  const auto& layout = state.layout;
  const auto place = [&](int id, windows_ui::Box box, Font font = Font::Body) {
    box.y += PageOffset(state);
    state.theme.Place(GetDlgItem(window, id), box, font);
  };
  place(active_view, layout.active, Font::Strong);
  place(archived_view, layout.archived, Font::Strong);
  place(profiles_label, layout.profile_label, Font::Small);
  place(profiles, layout.combo);
  place(open_folder, layout.folder, Font::Strong);
  FolderLabel(window, state, Named(Selected(window, state), state.archived));
  SendDlgItemMessageW(window, profiles, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), state.theme.Px(32));
  SendDlgItemMessageW(window, profiles, CB_SETITEMHEIGHT, 0, state.theme.Px(32));
  place(name_label, layout.name_label, Font::Small);
  place(name, layout.name);
  SetDlgItemTextW(window, name_label, layout.dense ? L"Name" : L"Profile name");
  place(create, layout.create, Font::Strong);
  place(rename, layout.rename, Font::Strong);
  place(archive_hint, layout.archive_hint);
  place(delete_profile, layout.erase, Font::Strong);
  SetDlgItemTextW(window, create, layout.dense ? L"New" : L"New profile");
  SetDlgItemTextW(window, archive_hint, layout.dense ? L"Restore a profile to play."
      : L"Your login and files are saved.\r\nRestore this profile to play again.");
  SetDlgItemTextW(window, delete_profile, layout.dense ? L"Delete…" : L"Delete permanently…");
  place(status_label, layout.status_label, Font::Small);
  place(status, layout.status);
  SetDlgItemTextW(window, status_label, layout.dense ? L"STATUS" : L"SESSION DETAILS");
  place(progress, layout.progress);
  place(refresh, layout.refresh, Font::Strong);
  place(repair, layout.repair, Font::Strong);
  SetDlgItemTextW(window, repair, layout.dense ? L"Repair" : L"Find or repair a profile");
  place(archive_profile, layout.archive, Font::Strong);
  SetDlgItemTextW(window, archive_profile, layout.dense ? L"Archive…" : L"Archive profile…");
  place(restore_profile, layout.restore, Font::Strong);
  place(play, layout.primary, Font::Strong);
  place(installation, layout.installation, Font::Small);
  if (state.maintenance) {
    state.theme.Place(GetDlgItem(window, profiles_tab), {24, 3, 120, 30}, Font::Strong);
    state.theme.Place(GetDlgItem(window, mod_tab), {156, 3, 120, 30}, Font::Strong);
    if (state.panel) {
      const auto bounds = state.theme.Rect({0, 36, layout.width, layout.height});
      state.panel->Place(bounds, state.theme.dpi);
    }
  }
}
void FitLayout(HWND window, Window& state) {
  auto available = state.theme.AvailableClient(window);
  available.height -= PageOffset(state);
  // The legacy picker still supports its minimum viewport. An optional page
  // shares that fixed content area; it must not enlarge the frame after a tab click.
  state.layout = windows_ui::PickerLayout(available, bool(state.maintenance));
  state.theme.SizeWindow(window, state.layout.width, state.layout.height + PageOffset(state));
}
void Text(HWND window, const std::wstring& text) {
  SetDlgItemTextW(window, status, text.c_str());
}
void Enable(HWND window, const Window& state) {
  const bool enabled = !state.busy && ProfileInput(state);
  const auto* entry = Selected(window, state);
  const bool named = Named(entry, state.archived);
  const auto activity = entry ? entry->value("activity", std::string{}) : std::string{};
  const bool stopped = enabled && named && !state.status_error && activity == "stopped";
  for (const int id : {profiles, refresh, repair, active_view, archived_view, open_folder})
    EnableWindow(GetDlgItem(window, id), enabled);
  for (const int id : {name, create})
    EnableWindow(GetDlgItem(window, id), enabled && !state.archived);
  EnableWindow(GetDlgItem(window, rename), enabled && !state.archived && named);
  EnableWindow(GetDlgItem(window, play), enabled && !state.archived && !state.status_error &&
               (activity == "stopped" || activity == "ordinary"));
  EnableWindow(GetDlgItem(window, archive_profile), stopped && !state.archived);
  EnableWindow(GetDlgItem(window, restore_profile), stopped && state.archived);
  EnableWindow(GetDlgItem(window, delete_profile), stopped && state.archived);
  FolderLabel(window, state, named);
}
void Select(HWND window, Window& state, bool edit_name = true, bool replace_status = true) {
  const auto selected = SendDlgItemMessageW(window, profiles, CB_GETCURSEL, 0, 0);
  if (selected == CB_ERR || static_cast<std::size_t>(selected) >= state.entries.size())
    return;
  const auto& entry = state.entries[static_cast<std::size_t>(selected)];
  state.selection = entry.at("id").get<std::string>();
  if (edit_name)
    SetDlgItemTextW(window, name, Wide(entry.at("name").get<std::string>()).c_str());
  const auto activity = entry.value("activity", std::string{"unavailable"});
  if (replace_status) {
    state.status_error = false;
    state.theme.Error(GetDlgItem(window, status), false);
  }
  Enable(window, state);
  if (!replace_status)
    return;
  Text(window,
       activity == "running" ? (entry.at("kind") == "windows-user" ? L"Your ordinary game is already running."
                                                                  : L"This profile is running. Close its game to archive it.")
       : activity == "unavailable"
           ? L"This profile needs attention. Refresh before launching."
       : state.archived ? L"Restore moves this profile back to Active. Permanent deletion removes its local data."
       : entry.at("kind") == "windows-user" ? L"Uses your existing Windows login and normal game settings."
           : L"Uses this profile's saved login, settings and sign-in browser. A new profile starts at sign-in.");
}
std::wstring Label(const Json& entry) {
  auto label = entry.at("name").get<std::string>();
  if (entry.at("kind") == "windows-user")
    label += " (existing setup)";
  if (entry.value("activity", std::string{}) == "running")
    label += " (running)";
  else if (entry.value("activity", std::string{}) == "unavailable")
    label += " (needs attention)";
  return Wide(label);
}
void Populate(HWND window, Window& state, bool quiet = false) {
  const auto& next = state.reply.at("profiles");
  const auto& issues = state.reply.at("issues");
  if (quiet && state.entries == next && state.issues == issues)
    return;
  const auto current = SendDlgItemMessageW(window, profiles, CB_GETCURSEL, 0, 0);
  std::string previous_activity, previous_kind;
  if (quiet && current != CB_ERR && static_cast<std::size_t>(current) < state.entries.size()) {
    const auto& entry = state.entries[static_cast<std::size_t>(current)];
    state.selection = entry.at("id").get<std::string>();
    previous_activity = entry.value("activity", std::string{});
    previous_kind = entry.at("kind").get<std::string>();
  }
  const auto previous_selection = state.selection;
  const bool issues_changed = state.issues != issues;
  const auto top = SendDlgItemMessageW(window, profiles, CB_GETTOPINDEX, 0, 0);
  bool same_rows = quiet && state.entries.size() == next.size();
  for (std::size_t i = 0; same_rows && i < next.size(); ++i)
    same_rows = state.entries[i].at("id") == next[i].at("id");
  if (!same_rows)
    SendDlgItemMessageW(window, profiles, CB_RESETCONTENT, 0, 0);
  // Never preselect an archive for deletion, including after a row disappears.
  int selected = -1, fallback = state.archived || next.empty() ? -1 : 0;
  bool labels_changed = !same_rows;
  for (std::size_t i = 0; i < next.size(); ++i) {
    const auto& entry = next[i];
    if (!state.archived && entry.at("kind") == "windows-user")
      fallback = static_cast<int>(i);
    const auto wide = Label(entry);
    if (!same_rows)
      SendDlgItemMessageW(window, profiles, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide.c_str()));
    else if (wide != Label(state.entries[i])) {
      SendDlgItemMessageW(window, profiles, CB_DELETESTRING, i, 0);
      SendDlgItemMessageW(window, profiles, CB_INSERTSTRING, i, reinterpret_cast<LPARAM>(wide.c_str()));
      labels_changed = true;
    }
    if (entry.at("id").get<std::string>() == state.selection)
      selected = static_cast<int>(i);
  }
  state.entries = next;
  state.issues = issues;
  state.ready = true;
  if (selected < 0)
    selected = fallback;
  if (selected >= 0) {
    if (labels_changed)
      SendDlgItemMessageW(window, profiles, CB_SETCURSEL, selected, 0);
    const auto& entry = state.entries[static_cast<std::size_t>(selected)];
    const bool changed = entry.at("id") != previous_selection || entry.at("kind") != previous_kind ||
                         entry.value("activity", std::string{}) != previous_activity || issues_changed;
    Select(window, state, !quiet, !quiet || (!state.status_error && changed));
  } else {
    state.selection.clear();
    SendDlgItemMessageW(window, profiles, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
    if (!quiet)
      SetDlgItemTextW(window, name, L"");
    Enable(window, state);
    if (!quiet || !state.status_error)
      Text(window, state.archived
          ? (state.entries.empty() ? L"No archived profiles." : L"Choose an archived profile to manage its files.")
          : L"No saved profiles are available. Enter a name to create one, or refresh to check again.");
  }
  if (quiet && labels_changed && top != CB_ERR && !state.entries.empty())
    SendDlgItemMessageW(window, profiles, CB_SETTOPINDEX,
                        std::min<std::size_t>(static_cast<std::size_t>(top), state.entries.size() - 1), 0);
  if (!state.issues.empty() && (!quiet || !state.status_error))
    Text(window, L"Some profiles need attention. Their catalog or session data could not be verified.");
}
Json LauncherState(const Window& state, bool archived, bool ensure_default) {
  return Call({{"operation", "launcher-state"}, {"gameDirectory", PathText(state.game)},
               {"archived", archived}, {"ensureDefault", ensure_default && !archived}});
}
void Observe(HWND window, Window& state, bool fresh = false) {
  if (!state.ready || state.busy || !IsWindowEnabled(window))
    return;
  if (state.observing) {
    state.observe_again |= fresh;
    return;
  }
  if (state.worker.joinable())
    state.worker.join();
  state.observation_reply = nullptr;
  state.observing = true;
  try {
    state.worker = std::thread([window, &state] {
      try {
        // Idle observation must not create Default or take over a player's
        // diagnostic. Explicit Refresh continues to report catalog failures.
        state.observation_reply = LauncherState(state, state.archived, false);
      } catch (...) {
      }
      PostMessageW(window, completed, 0, 0);
    });
  } catch (...) {
    state.observing = false;
  }
}
void Reconcile(HWND window, Window& state) {
  if (state.busy || !IsWindowEnabled(window) || SendDlgItemMessageW(window, profiles, CB_GETDROPPEDSTATE, 0, 0))
    return;
  if (!state.deferred_reply.is_null()) {
    state.reply = std::exchange(state.deferred_reply, Json{});
    Populate(window, state, true);
  }
}
void RunProfileAction(Window& state, const Json& request) {
  const auto result = Call(request);
  const auto& operation = request.at("operation");
  if (operation == "catalog-location") {
    state.open(Wide(result.at("catalogRoot").get<std::string>()));
    return;
  }
  if (operation == "delete") {
    if (result.at("id") != request.at("id") || result.at("deleted") != true)
      throw std::runtime_error("The catalog did not confirm deletion. Refresh to check the profile.");
    state.completed_selection.clear();
    state.notice = "Profile permanently deleted.";
    return;
  }
  const auto& profile = result.at("profile");
  if (request.contains("id") && profile.at("id") != request.at("id"))
    throw std::runtime_error("The selected profile changed. Refresh and try again.");
  const auto warning = result.value("labelWarning", std::string{});
  if (operation == "label") {
    if (!Named(&profile, state.archived) || profile.at("revision") != request.at("expectedRevision"))
      throw std::runtime_error("The selected folder changed. Refresh and try again.");
    state.notice = warning;
    state.open(Wide(profile.at("directory").get<std::string>()));
    return;
  }
  state.completed_selection = profile.at("id").get<std::string>();
  if (operation == "archive" || operation == "restore") {
    state.completed_archived = operation == "archive";
    state.notice = (state.completed_archived ? "Archived " : "Restored ") + profile.at("name").get<std::string>() + ".";
  }
  if (!warning.empty())
    state.notice += (state.notice.empty() ? "" : "\r\n") + warning;
}
void Begin(HWND window, Window& state, Json request) {
  if (state.busy || !ProfileInput(state))
    return;
  if (state.observing) {
    // An explicit action waits for the one observer instead of racing it or
    // losing a click. The observer's result will not overwrite this operation.
    state.pending_request = std::move(request);
    state.busy = true;
    SyncPages(window, state);
    return;
  }
  if (state.worker.joinable())
    state.worker.join();
  state.busy = true;
  state.observe_again = false;
  state.deferred_reply = nullptr;
  state.status_error = false;
  state.error.clear();
  state.reply = nullptr;
  state.notice.clear();
  state.completed_archived = request.value("archived", state.archived);
  state.completed_selection = state.completed_archived == state.archived ? state.selection
                            : state.completed_archived ? std::string{} : state.last_active;
  state.theme.Error(GetDlgItem(window, status), false);
  SendDlgItemMessageW(window, progress, PBM_SETMARQUEE, TRUE, 40);
  SyncPages(window, state);
  const auto& operation = request.at("operation");
  Text(window, operation == "launcher-launch" ? L"Starting game and checking the selected profile…"
             : operation == "label" || operation == "catalog-location" ? L"Opening folder…"
             : operation == "archive" ? L"Archiving profile…"
             : operation == "restore" ? L"Restoring profile…"
             : operation == "delete" ? L"Deleting profile…" : L"Loading profiles…");
  try {
    state.worker = std::thread([window, &state, request = std::move(request)] {
      bool refreshing = false;
      try {
        if (request.at("operation") == "launcher-launch") {
          auto admission = state.admit();
          if (!admission)
            throw std::runtime_error("The installed runtime could not be admitted.");
          const auto launched = Call(request);
          if (launched.at("profile").at("id") != request.at("id") || launched.at("processId").get<std::uint64_t>() == 0)
            throw std::runtime_error("The game did not confirm the selected profile and process.");
          state.completed_selection = launched.at("profile").at("id").get<std::string>();
          // The shared launch owner reports readiness for this exact ID and process.
          const auto readiness = launched.at("readiness").get<std::string>();
          if (readiness != "ready" && readiness != "ordinary")
            throw std::runtime_error("The game did not confirm launch readiness.");
        } else if (request.at("operation") != "launcher-state") {
          RunProfileAction(state, request);
        }
        if (request.at("operation") != "label" && request.at("operation") != "catalog-location") {
          refreshing = true;
          state.reply = LauncherState(state, state.completed_archived, true);
        }
      } catch (const std::exception& error) {
        if (refreshing && !state.notice.empty())
          state.error = "Refresh failed. ";
        state.error += error.what();
      } catch (...) {
        state.error = "The profile operation could not finish. Check sessions before retrying a launch.";
      }
      PostMessageW(window, completed, 0, 0);
    });
  } catch (...) {
    SendDlgItemMessageW(window, progress, PBM_SETMARQUEE, FALSE, 0);
    state.busy = false;
    SyncPages(window, state);
    throw;
  }
}
void SyncPages(HWND window, Window& state) {
  if (state.maintenance) {
    const bool locked = state.busy || (state.panel && (state.panel->Busy() || state.panel->Reading()));
    EnableWindow(GetDlgItem(window, profiles_tab), !locked);
    EnableWindow(GetDlgItem(window, mod_tab), !locked);
  }
  const auto show = [&](int id, bool visible) {
    ShowWindow(GetDlgItem(window, id), visible && !state.mod_selected ? SW_SHOW : SW_HIDE);
  };
  for (const int id : {profiles, profiles_label, status, status_label, progress, refresh, repair, installation,
                       active_view, archived_view, open_folder})
    show(id, true);
  for (const int id : {name, name_label, create, rename, archive_profile, play})
    show(id, !state.archived);
  for (const int id : {archive_hint, restore_profile, delete_profile})
    show(id, state.archived);
  SetDlgItemTextW(window, profiles_label, state.archived ? L"ARCHIVED PROFILE" : L"LAUNCH PROFILE");
  if (state.panel) {
    state.panel->ExternalBusy(state.busy);
    ShowWindow(state.panel->Window(), state.mod_selected ? SW_SHOW : SW_HIDE);
  }
  Enable(window, state);
  state.theme.ComboPrompt(GetDlgItem(window, profiles), state.busy ? L"Loading profiles…"
                          : state.archived ? L"Choose an archived profile" : L"Choose a profile");
  InvalidateRect(GetDlgItem(window, active_view), nullptr, TRUE);
  InvalidateRect(GetDlgItem(window, archived_view), nullptr, TRUE);
  InvalidateRect(window, nullptr, TRUE);
}
void RegisterMaintenance(HWND window, Window& state) {
  if (!state.presentation || state.presentation_registered) return;
  // One top-level view owns this installation. Its repair alias selects Mod;
  // ordinary launcher requests only reveal the current page and pending work.
  state.presentation->Attach(window, [window, &state] { FitLayout(window, state); Layout(window, state); }, {},
                            [window, &state] { SelectMod(window, state, true); });
  state.presentation_registered = true;
}
void SelectMod(HWND window, Window& state, bool reveal) {
  if (!state.maintenance || state.close_requested) return;
  if (state.busy || state.profile_dialog) {
    state.pending_mod_reveal |= reveal;
    return;
  }
  if (!reveal && state.panel && state.panel->Busy()) return;
  RegisterMaintenance(window, state);
  if (!state.presentation) { Text(window, L"The existing maintenance window was shown."); return; }
  if (!state.panel) {
    auto panel = std::make_unique<windows_ui::MaintenancePanel>(window, state.game, *state.maintenance, state.appearance,
        [window] { PostMessageW(window, panel_changed, 0, 0); },
        [window] { PostMessageW(window, WM_CLOSE, 0, 0); });
    state.panel = std::move(panel);
  }
  state.mod_selected = true;
  if (reveal) FitLayout(window, state);
  Layout(window, state); SyncPages(window, state);
}
LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    state = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }
  try {
    if (state) {
      if (state->presentation) {
        LRESULT result = 0;
        if (state->presentation->HandleMessage(window, message, wparam, lparam, result)) return result;
      }
      if (const auto color = state->theme.Colors(message, wparam, lparam))
        return color;
      if (message == WM_PAINT) {
        const auto& layout = state->layout;
        state->theme.Paint(window, {layout.cards[0], layout.cards[1]}, layout.footer, state->appearance, L"Profiles",
                           state->archived ? L"Manage saved profiles without launching the game."
                                           : L"Choose your login. Keep each setup separate.",
                           state->archived ? L"ARCHIVE" : L"QUICK LAUNCH",
                           state->archived ? std::initializer_list<windows_ui::Box>{}
                                           : std::initializer_list<windows_ui::Box>{layout.name_field},
                           layout.compact, PageOffset(*state));
        return 0;
      }
      if (message == WM_ERASEBKGND)
        return 1;
      if (message == WM_DRAWITEM) {
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
        const auto primary = item.CtlID == profiles_tab || item.CtlID == mod_tab ? (state->mod_selected ? mod_tab : profiles_tab)
                           : item.CtlID == active_view || item.CtlID == archived_view ? (state->archived ? archived_view : active_view)
                           : state->archived ? restore_profile : play;
        if (state->theme.DrawButton(item, primary) || state->theme.DrawCombo(item))
          return TRUE;
      }
      if (message == WM_MEASUREITEM && wparam == profiles) {
        reinterpret_cast<MEASUREITEMSTRUCT*>(lparam)->itemHeight = state->theme.Px(32);
        return TRUE;
      }
      if (message == DM_GETDEFID)
        return state->mod_selected || state->archived ? 0 : MAKELRESULT(play, DC_HASDEFID);
      if (message == WM_DPICHANGED) {
        state->theme.DpiChanged(window, wparam, lparam);
        FitLayout(window, *state);
        Layout(window, *state);
        return 0;
      }
      if (message == WM_SETTINGCHANGE || message == WM_THEMECHANGED) {
        windows_ui::RequireUsableClient(
            state->theme.AvailableClient(window, GetDpiForWindow(window), state->theme.WorkArea(window)));
        state->theme.Attach(window);
        FitLayout(window, *state);
        Layout(window, *state);
        InvalidateRect(window, nullptr, TRUE);
        return 0;
      }
      if (message == WM_WINDOWPOSCHANGED && GetDlgItem(window, play) && GetDpiForWindow(window) == state->theme.dpi &&
          state->theme.WorkAreaChanged(window)) {
        FitLayout(window, *state);
        Layout(window, *state);
        InvalidateRect(window, nullptr, TRUE);
      }
      if (message == reveal_mod) {
        SelectMod(window, *state, true);
        return 0;
      }
      if (state->profile_dialog && (message == WM_COMMAND || message == WM_CLOSE))
        return 0;
      if (message == WM_COMMAND && state->mod_selected && state->panel && state->panel->Reading()) {
        if (LOWORD(wparam) == IDCANCEL)
          SendMessageW(state->panel->Window(), WM_COMMAND, IDCANCEL, 0);
        return 0;
      }
      if (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL) {
        SendMessageW(window, WM_CLOSE, 0, 0);
        return 0;
      }
      if (message == WM_TIMER && wparam == observation_timer && !IsIconic(window)) {
        Observe(window, *state);
        return 0;
      }
      if (message == WM_ACTIVATE && LOWORD(wparam) != WA_INACTIVE)
        Observe(window, *state, true);
      if (message == reconcile) {
        Reconcile(window, *state);
        Observe(window, *state, true);
        return 0;
      }
      if (message == panel_changed) {
        SyncPages(window, *state);
        if (state->close_requested && !state->busy && (!state->panel || !state->panel->Busy())) DestroyWindow(window);
        return 0;
      }
    }
    if (state && message == completed) {
      state->worker.join();
      if (state->observing) {
        state->observing = false;
        if (state->close_requested) {
          state->pending_request = nullptr;
          state->busy = false;
          if (!state->panel || !state->panel->Busy()) DestroyWindow(window);
          return 0;
        }
        if (!state->pending_request.is_null()) {
          const auto request = std::exchange(state->pending_request, Json{});
          state->busy = false;
          Begin(window, *state, request);
          return 0;
        }
        if (!state->observation_reply.is_null())
          state->deferred_reply = std::exchange(state->observation_reply, Json{});
        Reconcile(window, *state);
        if (std::exchange(state->observe_again, false))
          Observe(window, *state);
        return 0;
      }
      state->busy = false;
      SendDlgItemMessageW(window, progress, PBM_SETMARQUEE, FALSE, 0);
      if (state->error.empty()) {
        if (!state->reply.is_null()) {
          if (!state->archived && state->completed_archived)
            state->last_active = state->selection;
          state->archived = state->completed_archived;
          state->selection = std::move(state->completed_selection);
          Populate(window, *state);
        } else {
          // Opening Explorer must not replace an unfinished name edit.
          Select(window, *state, false);
          if (state->selection.empty())
            Text(window, L"Opened the Profiles folder.");
        }
        if (!state->notice.empty()) {
          if (!state->issues.empty())
            state->notice += " Some profiles need attention.";
          Text(window, Wide(state->notice));
        }
      } else {
        state->status_error = true;
        state->theme.Error(GetDlgItem(window, status), true);
        EnableWindow(GetDlgItem(window, play), FALSE);
        Text(window, Wide(state->notice.empty() ? state->error : state->notice + "\r\n" + state->error));
      }
      SyncPages(window, *state);
      if (!state->busy && std::exchange(state->pending_mod_reveal, false))
        SelectMod(window, *state, true);
      if (state->close_requested && (!state->panel || !state->panel->Busy())) DestroyWindow(window);
      return 0;
    }
    if (state && message == WM_COMMAND && state->maintenance) {
      if (LOWORD(wparam) == mod_tab) { SelectMod(window, *state); return 0; }
      if (LOWORD(wparam) == profiles_tab) {
        if (!state->busy && (!state->panel || !state->panel->Busy())) {
          state->mod_selected = false;
          SyncPages(window, *state);
          if (!state->ready) Begin(window, *state, {{"operation", "launcher-state"}});
        }
        return 0;
      }
      if (state->mod_selected) return 0;
    }
    if (state && message == WM_COMMAND && !state->busy && IsWindowEnabled(window) && ProfileInput(*state)) {
      const auto id = LOWORD(wparam);
      if (id == profiles && (HIWORD(wparam) == CBN_DROPDOWN || HIWORD(wparam) == CBN_CLOSEUP)) {
        if (HIWORD(wparam) == CBN_DROPDOWN)
          Observe(window, *state, true);
        else
          // Selection notifications can follow CLOSEUP. Reconcile only once
          // the native dropdown has finished applying that user's selection.
          PostMessageW(window, reconcile, 0, 0);
        return 0;
      }
      if (id == profiles && HIWORD(wparam) == CBN_SELCHANGE) {
        Select(window, *state);
        return 0;
      }
      if (HIWORD(wparam) != BN_CLICKED || !IsWindowEnabled(GetDlgItem(window, id)))
        return 0;
      if (id == active_view || id == archived_view) {
        if ((id == archived_view) != state->archived)
          Begin(window, *state, {{"operation", "launcher-state"}, {"archived", id == archived_view}});
        return 0;
      }
      if (id == refresh) {
        Begin(window, *state, {{"operation", "launcher-state"}});
        return 0;
      }
      if (id == repair) {
        ProfileDialog dialog(window, *state);
        ShowWindowsProfileRecovery(state->game, window);
        Begin(window, *state, {{"operation", "launcher-state"}});
        return 0;
      }
      const auto* entry = Selected(window, *state);
      if (id == open_folder) {
        if (Named(entry, state->archived))
          Begin(window, *state, {{"operation", "label"}, {"id", state->selection},
                                 {"expectedRevision", entry->at("revision")}, {"archived", state->archived}});
        else if (!entry || entry->at("kind") == "windows-user")
          Begin(window, *state, {{"operation", "catalog-location"}});
        return 0;
      }
      if (id == archive_profile || id == restore_profile || id == delete_profile) {
        if (!Named(entry, state->archived) || entry->at("activity") != "stopped" ||
            state->archived != (id != archive_profile) || state->status_error)
          return 0;
        // Freeze identity and revision before opening a nested dialog loop.
        const auto action = id == archive_profile ? "archive" : id == restore_profile ? "restore" : "delete";
        Json request{{"operation", action}, {"id", state->selection}, {"expectedRevision", entry->at("revision")}};
        ProfileDialog dialog(window, *state);
        if (id != restore_profile && !windows_ui::ConfirmProfileChange(window, Wide(entry->at("name").get<std::string>()),
                                                                      Wide(state->selection), id == delete_profile))
          return 0;
        if (id == delete_profile) {
          request["archived"] = true;
          request["permanent"] = true;
        }
        Begin(window, *state, std::move(request));
        return 0;
      }
      if (state->archived)
        return 0;
      std::array<wchar_t, 256> input{};
      GetDlgItemTextW(window, name, input.data(), static_cast<int>(input.size()));
      if (id == create)
        Begin(window, *state,
              {{"operation", "create"}, {"name", Utf8(input.data())}, {"gameDirectory", PathText(state->game)}});
      if (id == rename && Named(entry, false))
        Begin(window, *state, {{"operation", "rename"}, {"id", state->selection}, {"name", Utf8(input.data())},
                               {"expectedRevision", entry->at("revision")}});
      if (id == play && entry)
        Begin(window, *state,
              {{"operation", "launcher-launch"}, {"id", state->selection}, {"gameDirectory", PathText(state->game)}});
      return 0;
    }
    if (state && message == WM_CLOSE) {
      if (state->panel) state->panel->RequestClose();
      if (state->busy || (state->panel && state->panel->Busy())) {
        state->close_requested = true;
        Text(window, L"Please wait for this operation to finish before closing.");
        return 0;
      }
    }
    if (message == WM_DESTROY) {
      PostQuitMessage(0);
      return 0;
    }
  } catch (const std::exception& error) {
    if (state) {
      state->status_error = true;
      state->theme.Error(GetDlgItem(window, status), true);
    }
    Text(window, Wide(error.what()));
  } catch (...) {
    if (state) {
      state->status_error = true;
      state->theme.Error(GetDlgItem(window, status), true);
    }
    Text(window, L"The profile window could not complete the operation.");
  }
  return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace
#include "recovery_view.inc"
void ShowWindowsLauncher(const std::filesystem::path& game_directory,
                         std::function<std::unique_ptr<LauncherAdmission>()> admit_launch,
                         const WindowsLauncherAppearance& appearance,
                         const WindowsMaintenancePanelOptions* maintenance, WindowsLauncherPage initial_page) {
  windows_ui::RunPicker(game_directory, std::move(admit_launch), appearance, maintenance, initial_page, OpenInExplorer);
}
void windows_ui::RunPicker(const std::filesystem::path& game_directory,
                           std::function<std::unique_ptr<LauncherAdmission>()> admit_launch,
                           const WindowsLauncherAppearance& appearance,
                           const WindowsMaintenancePanelOptions* maintenance, WindowsLauncherPage initial_page,
                           FolderOpener open) {
  if (!game_directory.is_absolute() || !admit_launch)
    throw std::invalid_argument("The launcher requires an explicit installation and runtime admission.");
  if (maintenance && !maintenance->inspect)
    throw std::invalid_argument("The optional maintenance page requires an inspection producer.");
  if (initial_page == WindowsLauncherPage::Mod && !maintenance)
    throw std::invalid_argument("The Mod page requires a maintenance producer.");
  auto presentation = std::make_unique<WindowsMaintenancePresentation>(
      game_directory, "launcher", maintenance ? "repair" : "");
  if (presentation->Existing()) {
    if (initial_page == WindowsLauncherPage::Mod)
      (void)ShowExistingWindowsMaintenanceView(game_directory, "repair");
    return;
  }
  windows_ui::ThreadDpiScope dpi_scope;
  INITCOMMONCONTROLSEX common{sizeof(common), ICC_PROGRESS_CLASS};
  InitCommonControlsEx(&common);
  Window state;
  state.open = open;
  state.game = game_directory;
  state.admit = std::move(admit_launch);
  state.appearance = appearance;
  state.presentation = std::move(presentation);
  if (maintenance) state.maintenance = std::make_unique<WindowsMaintenancePanelOptions>(*maintenance);
  if (!appearance.app_user_model_id.empty())
    (void)SetCurrentProcessExplicitAppUserModelID(appearance.app_user_model_id.c_str());
  auto icon = [&](int width, int height) -> HICON {
    if (!appearance.icon_module || appearance.icon_resource <= 0)
      return nullptr;
    return static_cast<HICON>(LoadImageW(appearance.icon_module, MAKEINTRESOURCEW(appearance.icon_resource), IMAGE_ICON,
                                         width, height, LR_SHARED));
  };
  const auto large_icon = icon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
  const auto small_icon = icon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
  WNDCLASSW type{};
  type.lpfnWndProc = Procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.hIcon = large_icon;
  type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  type.lpszClassName = L"STFCProfilesLauncherV1";
  if (!RegisterClassW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    throw std::runtime_error("The profile window could not be registered.");
  const auto window = CreateWindowExW(WS_EX_APPWINDOW, type.lpszClassName, L"STFC Profiles",
                                      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, CW_USEDEFAULT,
                                      CW_USEDEFAULT, 640, 390, nullptr, nullptr, type.hInstance, &state);
  if (!window)
    throw std::runtime_error("The profile window could not open.");
  if (large_icon)
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large_icon));
  if (small_icon)
    SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_icon));
  try {
    state.theme.Attach(window);
    FitLayout(window, state);
    const auto control = [&](const wchar_t* kind, const wchar_t* text, int id, DWORD style, Font font = Font::Body,
                             bool card = true) {
      return state.theme.Control(window, kind, text, id, style, {0, 0, 1, 1}, font, card);
    };
    if (state.maintenance) {
      control(L"BUTTON", L"Play", profiles_tab, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
      control(L"BUTTON", L"Mod", mod_tab, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
    }
    control(L"BUTTON", L"Active", active_view, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
    control(L"BUTTON", L"Archived", archived_view, BS_OWNERDRAW | WS_TABSTOP, Font::Strong, false);
    state.theme.Muted(control(L"STATIC", L"LAUNCH PROFILE", profiles_label, 0, Font::Small));
    control(L"COMBOBOX", L"", profiles,
            CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP);
    control(L"BUTTON", L"Open profile folder", open_folder, BS_OWNERDRAW | WS_TABSTOP);
    state.theme.Muted(control(L"STATIC", L"Profile name", name_label, 0, Font::Small));
    state.theme.FieldControl(control(L"EDIT", L"", name, ES_AUTOHSCROLL | WS_TABSTOP));
    control(L"BUTTON", L"New profile", create, BS_OWNERDRAW | WS_TABSTOP);
    control(L"BUTTON", L"Rename", rename, BS_OWNERDRAW | WS_TABSTOP);
    control(L"STATIC", L"", archive_hint, SS_NOPREFIX, Font::Body);
    control(L"BUTTON", L"Delete permanently…", delete_profile, BS_OWNERDRAW | WS_TABSTOP);
    state.theme.Muted(control(L"STATIC", L"SESSION DETAILS", status_label, 0, Font::Small));
    control(L"EDIT", L"Loading profiles…", status,
            ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP);
    const auto rail = control(PROGRESS_CLASSW, L"", progress, PBS_MARQUEE, Font::Body, false);
    SetWindowTheme(rail, L"", L"");
    SendMessageW(rail, PBM_SETBARCOLOR, 0, state.theme.accent);
    SendMessageW(rail, PBM_SETBKCOLOR, 0, state.theme.field);
    control(L"BUTTON", L"Refresh", refresh, BS_OWNERDRAW | WS_TABSTOP);
    control(L"BUTTON", L"Find or repair a profile", repair, BS_OWNERDRAW | WS_TABSTOP);
    control(L"BUTTON", L"Archive profile…", archive_profile, BS_OWNERDRAW | WS_TABSTOP);
    control(L"BUTTON", L"Restore profile", restore_profile, BS_OWNERDRAW | WS_TABSTOP);
    control(L"BUTTON", L"Play", play, BS_OWNERDRAW | WS_TABSTOP);
    state.theme.Muted(
        control(L"EDIT", game_directory.c_str(), installation, ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP, Font::Small));
    Layout(window, state);
    RegisterMaintenance(window, state);
    if (initial_page == WindowsLauncherPage::Mod)
      SelectMod(window, state);
    else
      Begin(window, state, {{"operation", "launcher-state"}});
    if (!state.presentation->Present())
      throw std::runtime_error("The launcher could not be made visible.");
    if (!SetTimer(window, observation_timer, 1000, nullptr))
      throw std::runtime_error("The profile session observer could not start.");
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (state.mod_selected && state.panel && state.panel->Translate(message)) continue;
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
}
} // namespace stfc::profiles
