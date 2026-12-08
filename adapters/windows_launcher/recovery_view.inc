// Shared recovery presentation. All authority and mutations stay in the catalog,
// preference store and session coordinator; views only supply explicit choices.
namespace {
struct RecoveryWorkState {
  std::function<void()> action; std::exception_ptr error; std::thread worker;
};
INT_PTR CALLBACK RecoveryWorkProcedure(HWND window,UINT message,WPARAM,LPARAM lparam)
{
  auto* state=reinterpret_cast<RecoveryWorkState*>(GetWindowLongPtrW(window,DWLP_USER));
  if(message==WM_INITDIALOG) {
    state=reinterpret_cast<RecoveryWorkState*>(lparam);SetWindowLongPtrW(window,DWLP_USER,lparam);
    SetWindowTextW(window,L"STFC Profiles repair");
    const auto text=CreateWindowExW(0,L"STATIC",L"Working…\r\nPlease wait while recovery checks and preserves the selected data.",
        WS_CHILD|WS_VISIBLE,20,18,500,80,window,nullptr,GetModuleHandleW(nullptr),nullptr);
    SendMessageW(text,WM_SETFONT,reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),TRUE);
    try { state->worker=std::thread([window,state]{try{state->action();}catch(...){state->error=std::current_exception();}PostMessageW(window,WM_APP+83,0,0);}); }
    catch(...) {state->error=std::current_exception();EndDialog(window,IDOK);}
    return TRUE;
  }
  if(message==WM_APP+83){EndDialog(window,IDOK);return TRUE;}
  if(message==WM_CLOSE||message==WM_COMMAND)return TRUE;
  return FALSE;
}
void RecoveryWork(HWND owner,std::function<void()> action)
{
  struct alignas(DWORD) Template { DLGTEMPLATE dialog; WORD menu=0,window_class=0,title=0; } resource{};
  resource.dialog.style=WS_POPUP|WS_CAPTION|DS_MODALFRAME|DS_CENTER;resource.dialog.cx=300;resource.dialog.cy=75;
  RecoveryWorkState state{std::move(action)};
  const auto result=DialogBoxIndirectParamW(GetModuleHandleW(nullptr),&resource.dialog,owner,RecoveryWorkProcedure,reinterpret_cast<LPARAM>(&state));
  if(state.worker.joinable())state.worker.join();
  if(state.error)std::rethrow_exception(state.error);
  if(result==-1)throw std::runtime_error("The recovery progress window could not open; no operation was started.");
}
Json RecoveryCall(HWND owner,Json request)
{
  Json response;RecoveryWork(owner,[&]{response=Call(std::move(request));});return response;
}
struct RecoveryChoiceDialog {
  const std::wstring& heading; const std::wstring& content; const std::vector<std::wstring>& labels;
  bool reopen_review = false;
  WindowsMaintenancePresentation* presentation = nullptr;
};
INT_PTR CALLBACK RecoveryChoiceProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  auto* state = reinterpret_cast<RecoveryChoiceDialog*>(GetWindowLongPtrW(window, DWLP_USER));
  if (message == WM_INITDIALOG) {
    state = reinterpret_cast<RecoveryChoiceDialog*>(lparam); SetWindowLongPtrW(window, DWLP_USER, lparam);
    SetWindowTextW(window, state->heading.c_str()); RECT bounds{}; GetClientRect(window, &bounds);
    const int width = bounds.right, height = bounds.bottom;
    const auto control = [&](const wchar_t* type, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h) {
      HWND child = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, window,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
      SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE); return child;
    };
    control(L"STATIC", state->content.c_str(), 0, 1100, 18, 14, width-36, 54);
    if (state->reopen_review) {
      control(L"EDIT", state->labels.front().c_str(), ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP,
              1102, 18, 74, width - 36, height - 142);
    } else {
      const auto choices = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                   1101, 18, 74, width - 36, 250);
      control(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
              1102, 18, 112, width - 36, height - 180);
      for (const auto& label : state->labels) {
        auto first = label.substr(0, label.find(L'\n'));
        SendMessageW(choices, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(first.c_str()));
      }
      if (!state->labels.empty()) {
        SendMessageW(choices, CB_SETCURSEL, 0, 0);
        SetDlgItemTextW(window, 1102, state->labels.front().c_str());
      }
    }
    control(L"BUTTON", state->reopen_review ? L"Reopen" : L"Continue",
            (state->reopen_review ? BS_PUSHBUTTON : BS_DEFPUSHBUTTON) | WS_TABSTOP, IDOK, width-214, height-46, 92, 30);
    control(L"BUTTON", L"Close", (state->reopen_review ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON) | WS_TABSTOP,
            IDCANCEL, width-110, height-46, 92, 30);
    if (state->reopen_review)
      SendMessageW(window, DM_SETDEFID, IDCANCEL, 0);
    EnableWindow(GetDlgItem(window, IDOK), !state->labels.empty());
    if (state->presentation) {
      try {
        state->presentation->Attach(window);
        if (!state->presentation->Present()) EndDialog(window, -1);
      } catch (...) { EndDialog(window, -1); }
    }
    return TRUE;
  }
  if (state && state->presentation) {
    LRESULT result = 0;
    if (state->presentation->HandleMessage(window, message, wparam, lparam, result)) {
      SetWindowLongPtrW(window, DWLP_MSGRESULT, result);
      return TRUE;
    }
  }
  if (message == WM_COMMAND && state) {
    if (LOWORD(wparam) == 1101 && HIWORD(wparam) == CBN_SELCHANGE) {
      const auto selected = SendDlgItemMessageW(window, 1101, CB_GETCURSEL, 0, 0);
      if (selected >= 0 && static_cast<size_t>(selected) < state->labels.size()) SetDlgItemTextW(window, 1102, state->labels[selected].c_str());
      return TRUE;
    }
    if (LOWORD(wparam) == IDOK) {
      EndDialog(window, state->reopen_review ? 1000 : 1000 + SendDlgItemMessageW(window, 1101, CB_GETCURSEL, 0, 0));
      return TRUE;
    }
    if (LOWORD(wparam) == IDCANCEL) { EndDialog(window, IDCANCEL); return TRUE; }
  }
  if (message == WM_CLOSE) { EndDialog(window, IDCANCEL); return TRUE; }
  return FALSE;
}
int RecoveryChoose(HWND owner, const std::wstring& heading, const std::wstring& content,
                   const std::vector<std::wstring>& labels, WindowsMaintenancePresentation* presentation = nullptr)
{
  // User32-only modal controls also work in an unmanifested rundll32 host.
  // Importing TaskDialogIndirect would require a separate v6 activation contract.
  struct alignas(DWORD) Template { DLGTEMPLATE dialog; WORD menu = 0, window_class = 0, title = 0; } resource{};
  resource.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER;
  resource.dialog.cx = 340; resource.dialog.cy = 220;
  RecoveryChoiceDialog state{heading, content, labels, presentation != nullptr, presentation};
  const auto selected = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &resource.dialog, owner, RecoveryChoiceProcedure, reinterpret_cast<LPARAM>(&state));
  if (selected == -1)
    throw std::runtime_error("The recovery choices could not be displayed.");
  return selected < 1000 ? -1 : static_cast<int>(selected - 1000);
}
bool RecoveryConfirm(HWND owner, const std::wstring& text)
{
  return MessageBoxW(owner, text.c_str(), L"Confirm STFC Profiles repair",
      MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}
void RecoveryCatalogView(HWND owner)
{
  const auto inspection = RecoveryCall(owner,{{"operation", "inspect-recovery"}});
  Json entries = Json::array(); std::vector<std::wstring> labels;
  for (const auto& entry : inspection.at("entries")) {
    entries.push_back(entry);
    labels.push_back(Wide(entry.value("name", entry.at("entry").get<std::string>()) + " ("
        + entry.at("scope").get<std::string>() + ")\n" + entry.value("problem", std::string{"Published metadata is readable."})));
  }
  const int selected = RecoveryChoose(owner, L"Inspect profile data", L"No files change until you select and confirm an action.", labels);
  if (selected < 0) return;
  const auto& entry = entries.at(selected); labels.clear();
  if(!entry.contains("revision")||entry.at("actions").empty())throw std::runtime_error(entry.value("problem",std::string{"This entry cannot be modified safely. Original data is retained."}));
  for (const auto& action : entry.at("actions")) {
    const auto value = action.get<std::string>();
    labels.push_back(value == "retain-stale-receipts" ? L"Reconcile stale session evidence\nRetain receipts only after fresh game and browser inactivity checks. Profile data stays in place."
      : value == "keep-current" ? L"Keep current metadata\nRetain interrupted writes outside the active profile."
      : value == "restore-metadata" ? L"Restore pending metadata\nChoose a complete, validated interrupted write."
      : value == "complete-creation" ? L"Finish profile creation\nPublish the original staged profile ID."
      : L"Set entry aside\nRetain the whole entry outside active and archived profiles. It can be restored later.");
  }
  const int action = RecoveryChoose(owner, L"Choose a recovery action", Wide(entry.value("problem", std::string{})), labels);
  if (action < 0) return;
  Json request{{"operation", "repair-catalog"}, {"scope", entry.at("scope")}, {"entry", entry.at("entry")},
      {"expectedRevision", entry.at("revision")}, {"action", entry.at("actions").at(action)}, {"confirmed", true}};
  if (request.at("action") == "restore-metadata") {
    labels.clear(); for (const auto& value : entry.at("candidateDetails")) labels.push_back(Wide(value.at("name").get<std::string>()
        + " ("+value.at("kind").get<std::string>()+")\n"+value.at("file").get<std::string>()+"\nRevision "+value.at("revision").get<std::string>()));
    const auto candidate = RecoveryChoose(owner, L"Choose validated metadata", L"Original metadata and interrupted files will be preserved.", labels);
    if (candidate < 0) return; request["candidate"] = entry.at("candidates").at(candidate);
  }
  if (!RecoveryConfirm(owner, L"Apply this action to " + Wide(entry.value("name", entry.at("entry").get<std::string>()))
      + L"?\n\nOriginal data will be retained. A running profile or changed selection will block the action.")) return;
  (void)RecoveryCall(owner,request);
}
void RecoveryRetainedView(HWND owner)
{
  const auto inspection = RecoveryCall(owner,{{"operation", "inspect-recovery"}});
  Json entries = Json::array(); std::vector<std::wstring> labels;
  for (const auto& entry : inspection.at("retained")) {
    entries.push_back(entry); labels.push_back(Wide(entry.contains("recoveryId")?entry.at("entry").get<std::string>() + "\nRestore to " + entry.at("scope").get<std::string>():entry.value("problem",std::string{"Unreadable retained entry"})));
  }
  const int selected = RecoveryChoose(owner, L"Restore an entry set aside", L"Restoration keeps the original immutable ID and refuses an occupied destination.", labels);
  if (selected < 0 || !RecoveryConfirm(owner, L"Restore this retained entry to its original catalog location?")) return;
  const auto& entry = entries.at(selected);
  if(!entry.contains("recoveryId"))throw std::runtime_error(entry.value("problem",std::string{"This retained entry cannot be restored safely."}));
  (void)RecoveryCall(owner,{{"operation", "repair-catalog"}, {"action", "restore-entry"}, {"recoveryId", entry.at("recoveryId")},
      {"expectedRevision", entry.at("revision")}, {"confirmed", true}});
}
void RecoveryPreferencesView(HWND owner)
{
  const auto state = RecoveryCall(owner,{{"operation", "list"}}); Json entries = Json::array(); std::vector<std::wstring> labels;
  for (const auto& entry : state.at("profiles")) if (entry.at("kind") == "isolated") {
    entries.push_back(entry); labels.push_back(Wide(entry.at("name").get<std::string>()));
  }
  const int selected = RecoveryChoose(owner, L"Inspect a profile backup", L"Close that profile and its isolated browser before restoring preferences.", labels);
  if (selected < 0) return;
  const auto id = entries.at(selected).at("id");
  const auto status = RecoveryCall(owner,{{"operation", "inspect-preferences"}, {"id", id}});
  if (!status.at("backupValid").get<bool>()) throw std::runtime_error("No authenticated preference backup is available. " + status.value("backupProblem", std::string{}));
  if (status.at("backupMatchesPrimary").get<bool>()) throw std::runtime_error("The authenticated backup already matches the current preferences. No repair is needed.");
  if (!RecoveryConfirm(owner, L"Restore the authenticated preference backup for " + Wide(entries.at(selected).at("name").get<std::string>())
      + L"?\n\nThis can restore an older saved login/settings state. Both existing files will be retained. No account details are displayed.")) return;
  (void)RecoveryCall(owner,{{"operation", "restore-preferences"}, {"id", id}, {"expectedRevision", status.at("revision")}, {"confirmed", true}});
}
void RecoverySessionsView(HWND owner, const std::filesystem::path& game)
{
  std::unique_ptr<MaintenanceCoordinator> storage;std::vector<MaintenanceRecoveryIntent> intents;
  RecoveryWork(owner,[&]{storage=std::make_unique<MaintenanceCoordinator>(DefaultCatalogRoot(),game);intents=storage->InterruptedReopenIntents();});
  auto& coordinator=*storage; std::vector<std::wstring> labels;
  for (const auto& intent : intents) labels.push_back(Wide(intent.phase + "\n" + std::to_string(intent.session_count) + " captured sessions. " + intent.problem));
  const int selected = RecoveryChoose(owner, L"Review interrupted session reopening", L"Saved intent cannot close games. Running sessions remain running.", labels);
  if (selected < 0) return;
  const auto& intent=intents.at(selected);
  const bool invalid=!intent.problem.empty();
  const auto action=RecoveryChoose(owner,L"Choose saved-group recovery",Wide(intent.problem),invalid
      ?std::vector<std::wstring>{L"Set this saved group aside\nPreserve its original bytes without reopening or closing games."}
      :std::vector<std::wstring>{L"Review and reopen stopped members",L"Set this saved group aside\nPreserve its original bytes without reopening or closing games."});
  if(action<0)return;
  if(invalid||action==1) {
    if(!RecoveryConfirm(owner,L"Set this saved group aside?\n\nIts original bytes will be retained. No game will be opened or closed."))return;
    RecoveryWork(owner,[&]{coordinator.DiscardInterruptedReopen(intent.id);});return;
  }
  RecoveryWork(owner,[&]{coordinator.ReviewInterruptedReopen(intents.at(selected).id);});
  std::wstring details;
  for (const auto& session : coordinator.Plan().sessions) details += Wide(session.label) + L"\n";
  if (!RecoveryConfirm(owner, L"Reopen the games that are still closed?\n\n" + details)) return;
  std::string failures;
  RecoveryWork(owner,[&]{
    coordinator.ReserveReopenRecovery();coordinator.Restart();
    for(const auto& session:coordinator.Plan().sessions)
      if(session.phase=="restart-failed"||session.phase=="needs-attention")
        failures+=session.label+": "+session.message+"\n";
    coordinator.Release();
  });
  if(!failures.empty())throw std::runtime_error("Some games couldn't reopen. Check the games below, then try again.\n\n"
      "Details for support\n"+failures);
}
} // namespace

WindowsInterruptedReopen InspectWindowsInterruptedReopen(const std::filesystem::path& game)
{
  try {
    const auto root = DefaultCatalogRoot();
    if (!std::filesystem::exists(root / ".locks"))
      return {};
    MaintenanceCoordinator coordinator(root, game);
    const auto intents = coordinator.InterruptedReopenIntents();
    if (intents.empty())
      return {};
    const auto& intent = intents.front();
    if (!intent.problem.empty())
      return {{}, intent.problem};
    coordinator.ReviewInterruptedReopen(intent.id);
    const auto& rows = coordinator.Plan().sessions;
    const auto running = std::ranges::count_if(rows, [](const auto& row) { return row.phase == "ready"; });
    return {intent.id, {}, static_cast<std::size_t>(running), rows.size()};
  } catch (const std::exception& error) {
    return {{}, error.what()};
  }
}

std::string ShowWindowsInterruptedReopen(const std::filesystem::path& game, std::string_view id,
                                         const std::function<bool()>& cancelled, HWND owner)
{
  WindowsMaintenancePresentation presentation(game, "sessions");
  if (presentation.Existing())
    return "A session review is already open. Finish or close it first.";
  const auto stopped = [&] { return cancelled && cancelled(); };
  std::unique_ptr<MaintenanceCoordinator> coordinator;
  const auto work = [&](const std::function<void()>& action) {
    if (owner)
      RecoveryWork(owner, action);
    else
      action(); // A Mod panel already owns a worker and shows progress.
  };
  work([&] {
    coordinator = std::make_unique<MaintenanceCoordinator>(DefaultCatalogRoot(), game);
    coordinator->ReviewInterruptedReopen(id);
  });
  std::wstring details;
  std::size_t missing = 0;
  for (const auto& row : coordinator->Plan().sessions) {
    const bool running = row.phase == "ready";
    if (!running)
      ++missing;
    details += Wide(row.label) + (running ? L" — Already running\r\n" : L" — Will reopen\r\n");
  }
  if (missing == 0)
    return "These games are already running.";
  if (stopped() || RecoveryChoose(owner, L"Reopen games", L"Review the games from your last restart. Open games stay open.",
                                   {details}, &presentation) < 0 || stopped())
    return {};
  work([&] {
    coordinator->ReserveReopenRecovery();
    coordinator->Restart();
    coordinator->Release();
  });
  const auto& rows = coordinator->Plan().sessions;
  const auto running = std::ranges::count_if(rows, [](const auto& row) {
    return row.phase == "ready" || row.phase == "started";
  });
  if (static_cast<std::size_t>(running) == rows.size())
    return "All games from this restart are running.";
  std::string problems;
  for (const auto& row : rows)
    if (row.phase != "ready" && row.phase != "started")
      problems += "\r\n" + row.label + ": " + row.message;
  return std::to_string(running) + " of " + std::to_string(rows.size()) + " games are running. "
         + "Check the game that couldn't reopen, then try again.\r\n\r\nDetails for support" + problems;
}

void ShowWindowsProfileRecovery(const std::filesystem::path& game, HWND owner)
{
  for (;;) {
    try {
      const int selected = RecoveryChoose(owner, L"Repair Profiles", L"Inspect real state, preserve damaged data, and choose what to recover.",
          {L"Inspect profile metadata\nRepair interrupted writes or set damaged entries aside.", L"Restore an entry set aside",
           L"Restore a preference backup", L"Recover an interrupted game update", L"Reopen an interrupted session group"});
      if (selected < 0) return;
      if (selected == 0) RecoveryCatalogView(owner);
      if (selected == 1) RecoveryRetainedView(owner);
      if (selected == 2) RecoveryPreferencesView(owner);
      if (selected == 3 && RecoveryConfirm(owner, L"Recover the interrupted official game update for\n" + game.wstring()
          + L"?\n\nAll sessions using this installation must be closed. Changed images require a valid rollback journal; unknown data is retained."))
        (void)RecoveryCall(owner,{{"operation", "recover-game-update"}, {"gameDirectory", PathText(game)}});
      if (selected == 4) RecoverySessionsView(owner, game);
    } catch (const std::exception& error) {
      MessageBoxW(owner, Wide(error.what()).c_str(), L"STFC Profiles repair", MB_OK | MB_ICONINFORMATION);
    }
  }
}
