#include "../src/maintenance_plan.h"
#include "../src/maintenance_close.h"
#include <Windows.h>
#include <limits>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <stfc_profiles/catalog.h>
#include <stfc_profiles/maintenance.h>
#include <stfc_profiles/session.h>
#include <thread>

using namespace stfc::profiles;
namespace fs = std::filesystem;
using Json = nlohmann::json;
namespace {
void Check(bool value, const char* message) {
  if (!value)
    throw std::runtime_error(message);
}
std::string Utf8(const fs::path& p) {
  auto s = p.u8string();
  return {s.begin(), s.end()};
}
fs::path Self() {
  std::wstring s(32768, L'\0');
  auto n = GetModuleFileNameW(nullptr, s.data(), static_cast<DWORD>(s.size()));
  s.resize(n);
  return fs::canonical(s);
}
template <class F> void Throws(F action, const char* message) {
  try {
    action();
  } catch (const std::exception&) {
    return;
  }
  throw std::runtime_error(message);
}
int RecoveryOwner(int argc, char** argv) {
  Check(argc==6,"Invalid disposable recovery-owner arguments");
  const auto root=fs::u8path(argv[2]),game=fs::u8path(argv[3]);
  const auto event_path=fs::u8path(argv[4]);
  const std::string stage=argv[5];
  const auto pause=[&] {
    auto event=OpenEventW(EVENT_MODIFY_STATE,FALSE,event_path.c_str());
    Check(event && SetEvent(event),"Disposable owner could not report its interruption point");
    CloseHandle(event);
    Sleep(INFINITE); // Parent kills this disposable owner after observing the event.
  };
  MaintenanceCoordinator owner(root,game); owner.Reserve();
  owner.Close([&](const auto& plan) {
    if (stage=="partial-stop" && std::ranges::any_of(plan.sessions,[](const auto& row){return row.phase=="closing";})) pause();
  },nullptr,std::chrono::seconds(10));
  if (stage=="closed") pause();
  owner.Restart([&](const auto& plan) {
    if (stage=="partial-reopen" && std::ranges::any_of(plan.sessions,[](const auto& row){return row.phase=="started";})) pause();
    if (stage=="suspended" && std::ranges::any_of(plan.sessions,[](const auto& row){
      return row.phase=="restarting" && row.restarted_process_id;
    })) pause();
  });
  throw std::runtime_error("Disposable recovery owner missed interruption point");
}
LRESULT CALLBACK FixtureWindow(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_CLOSE && GetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_IGNORE_CLOSE", nullptr, 0))
    return 0;
  if (m == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(h, m, w, l);
}
int FixtureMain(int argc, char** argv) {
  wchar_t root[32768]{};
  auto n = GetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_ROOT", root, 32768);
  Check(n && n < 32768, "No disposable catalog");
  const auto auth = MaintenanceAuthorizationFromEnvironment();
  InstallationLease install(root, Self().parent_path(), false, false, auth);
  std::unique_ptr<SessionLease> profile;
  if (argc > 2 && std::string_view(argv[1]) == "-stfc-profile") {
    profile = std::make_unique<SessionLease>(root, argv[2], auth);
    profile->MarkReady();
  }
  WNDCLASSW type{};
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpfnWndProc = FixtureWindow;
  type.lpszClassName = L"STFCMaintenanceDisposableFixture";
  RegisterClassW(&type);
  auto window = CreateWindowW(type.lpszClassName, L"Disposable game fixture", WS_OVERLAPPEDWINDOW, 0, 0, 180, 120,
                              nullptr, nullptr, type.hInstance, nullptr);
  Check(window != nullptr, "Fixture window failed");
  if (GetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_OWNED_ONLY", nullptr, 0)) {
    // Leave the unowned window hidden and show only a popup that it owns.
    window = CreateWindowW(type.lpszClassName, L"Disposable game popup", WS_POPUP, 0, 0, 80, 60,
                           window, nullptr, type.hInstance, nullptr);
    Check(window != nullptr, "Fixture popup failed");
  }
  ShowWindow(window, SW_SHOWNOACTIVATE);
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return 0;
}
struct Fixture {
  fs::path root, game, catalog, cwd;
  std::vector<HANDLE> children;
  Fixture() {
    wchar_t temp[MAX_PATH]{}, name[MAX_PATH]{};
    Check(GetTempPathW(MAX_PATH, temp) > 0, "No temp root");
    Check(GetTempFileNameW(temp, L"spm", 0, name) != 0, "No temp path");
    root = name;
    fs::remove(root);
    fs::create_directory(root);
    root = fs::canonical(root);
    game = root / "game";
    catalog = root / "catalog";
    cwd = game / "ordinary-cwd";
    fs::create_directories(cwd);
    fs::copy_file(Self(), game / "prime.exe");
    SetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_ROOT", catalog.c_str());
    (void)Call({{"operation", "list"}}); // Explicit setup; observation must not initialize storage.
  }
  ~Fixture() {
    for (auto h : children) {
      if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
        TerminateProcess(h, 199);
        WaitForSingleObject(h, 5000);
      }
      CloseHandle(h);
    }
    SetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_ROOT", nullptr);
    std::error_code e;
    fs::remove_all(root, e);
  }
  Json Call(Json j) {
    j["apiVersion"] = 2;
    j["root"] = Utf8(catalog);
    auto r = Json::parse(ExecuteCatalogRequest(j.dump()));
    Check(r.value("ok", false), "Fixture catalog operation failed");
    return r;
  }
  std::map<DWORD, Json> CloseEvents() const {
    std::ifstream input(catalog / "session-close.log");
    Check(input.is_open(), "Missing session-close log");
    std::map<DWORD, Json> events;
    for (std::string line; std::getline(input, line);) {
      for (const char* sensitive : {"Disposable game", "Synthetic profile", "alt.toml", "custom.log",
                                    "--tracking_payload", "synthetic-private-token"})
        Check(line.find(sensitive) == line.npos, "Session-close log disclosed private fixture data");
      const auto record = Json::parse(line);
      Check(record.at("utcMs").get<std::int64_t>() > 0, "Close diagnostic has no timestamp");
      events[record.at("pid").get<DWORD>()][record.at("event").get<std::string>()] = record;
    }
    return events;
  }
  std::string Profile(int index) {
    auto r = Call({{"operation", "create"}, {"name", "Synthetic profile " + std::to_string(index)}});
    auto id = r.at("profile").at("id").get<std::string>();
    std::ofstream(catalog / "profiles" / id / "player_prefs.bin") << "synthetic fixture only";
    std::ofstream(catalog / "profiles" / id / "player_prefs.bin.initialized") << "synthetic";
    return id;
  }
  DWORD Start(std::wstring arguments = L"", bool ordinary_cwd = false) {
    auto executable = game / "prime.exe";
    std::wstring command = L"\"" + executable.native() + L"\"" + arguments;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        (ordinary_cwd ? cwd : game).c_str(), &startup, &child)) {
      const auto error = GetLastError();
      throw std::runtime_error("Fixture did not start (Windows error " + std::to_string(error) + ")");
    }
    children.push_back(child.hProcess);
    CloseHandle(child.hThread);
    return child.dwProcessId;
  }
  void Wait(std::size_t count) {
    for (int i = 0; i < 100; ++i) {
      MaintenanceCoordinator c(catalog, game);
      if (c.Plan().sessions.size() == count && std::all_of(c.Plan().sessions.begin(), c.Plan().sessions.end(),
                                                           [](const auto& s) { return s.phase == "running"; })) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw std::runtime_error("Fixture sessions did not become observable");
  }
  void TrackSessions() {
    for (const auto& row:ObserveInstallationSessions(catalog,game)) {
      if (std::ranges::any_of(children,[&](HANDLE child){return GetProcessId(child)==row.process_id;})) continue;
      const auto child=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_TERMINATE|SYNCHRONIZE,FALSE,row.process_id);
      Check(child!=nullptr,"Could not retain disposable replacement"); children.push_back(child);
    }
  }
  void InterruptOwner(const wchar_t* stage) {
    const auto event_name=L"Local\\STFCRecoveryFixture-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    const auto event=CreateEventW(nullptr,TRUE,FALSE,event_name.c_str());
    Check(event!=nullptr && GetLastError()!=ERROR_ALREADY_EXISTS,"Could not reserve interruption event");
    auto command=L"\""+Self().native()+L"\" --recovery-owner \""+catalog.native()+L"\" \""+game.native()
      +L"\" \""+event_name+L"\" "+stage;
    STARTUPINFOW startup{sizeof(startup)}; PROCESS_INFORMATION child{};
    if (!CreateProcessW(Self().c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,root.c_str(),&startup,&child)) {
      CloseHandle(event); throw std::runtime_error("Could not start disposable recovery owner");
    }
    children.push_back(child.hProcess); CloseHandle(child.hThread);
    HANDLE wait[]{event,child.hProcess};
    const auto result=WaitForMultipleObjects(2,wait,FALSE,15000); CloseHandle(event);
    Check(result==WAIT_OBJECT_0,"Disposable recovery owner failed before interruption point");
    Check(TerminateProcess(child.hProcess,197) && WaitForSingleObject(child.hProcess,5000)==WAIT_OBJECT_0,
          "Could not interrupt disposable recovery owner");
    TrackSessions();
  }
};
void InterruptedReopenRecovery() {
  for (const auto* stage:{L"closed",L"partial-stop",L"partial-reopen",L"suspended"}) {
    Fixture f; f.Start(L" -ccm synthetic-one.toml"); f.Start(L" -ccm synthetic-two.toml"); f.Wait(2);
    f.InterruptOwner(stage);
    const bool partial=std::wstring_view(stage)==L"partial-stop" || std::wstring_view(stage)==L"partial-reopen";
    f.Wait(partial ? 1 : 0);
    MaintenanceCoordinator recovery(f.catalog,f.game);
    const auto intents=recovery.InterruptedReopenIntents();
    Check(intents.size()==1 && intents[0].problem.empty() && intents[0].session_count==2,
          "Interrupted owner lost its exact durable group");
    recovery.ReviewInterruptedReopen(intents[0].id);
    Check(recovery.Plan().sessions.size()==2,"Recovery added or omitted a captured session");
    Check(std::ranges::count_if(recovery.Plan().sessions,[](const auto& row){return row.phase=="ready";})==(partial ? 1 : 0),
          "Recovery did not preserve existing live members");
    Throws([&]{recovery.Reserve();},"Old intent could reserve shutdown authority");
    Throws([&]{recovery.Close();},"Old intent could close games without new confirmation");
    recovery.ReserveReopenRecovery();
    Throws([&]{recovery.ImportContinuationResult(recovery.ExportPlan());},
           "Reopen-only recovery accepted producer continuation results");
    Throws([&]{recovery.Close();},"Reopen-only confirmation granted shutdown authority");
    Throws([&]{recovery.WithStoppedInstallation([](const auto&){});},"Reopen-only confirmation granted install authority");
    recovery.Restart([&](const auto&){f.TrackSessions();}); f.Wait(2); f.TrackSessions();
    recovery.Restart({},true); f.Wait(2);
    Check(recovery.InterruptedReopenIntents().empty(),"Completed recovery remained actionable");
    recovery.Release();
  }
  std::cout<<"Owner death after partial stop/reopen and suspended startup preserves group, skips live games and grants no shutdown authority passed\n";
}
void InterruptedReopenRejectsChangedState() {
  Fixture f; f.Start(L" -ccm synthetic-private-route.toml"); f.Wait(1); f.InterruptOwner(L"closed"); f.Wait(0);
  MaintenanceCoordinator recovery(f.catalog,f.game);
  const auto id=recovery.InterruptedReopenIntents().at(0).id;
  recovery.ReviewInterruptedReopen(id);
  const auto live=f.Start(L" -ccm synthetic-private-route.toml"); f.Wait(1);
  Throws([&]{recovery.ReserveReopenRecovery();},"Changed live group bypassed fresh confirmation");
  recovery.ReviewInterruptedReopen(id);
  Check(recovery.Plan().sessions[0].phase=="ready","Fresh review did not recognize manual relaunch");
  fs::path saved;
  for (const auto& file:fs::directory_iterator(f.catalog/".locks"))
    if (file.path().filename().string().ends_with(id+".bin")) saved=file.path();
  Check(!saved.empty(),"Could not find disposable retained intent");
  std::ifstream input(saved,std::ios::binary); const std::string encrypted{std::istreambuf_iterator<char>(input),{}};
  input.close();
  Check(encrypted.find("synthetic-private-route")==encrypted.npos,"Retained argument route was not protected");
  std::ofstream(saved,std::ios::binary|std::ios::trunc)<<"interrupted ciphertext";
  const auto corrupt=recovery.InterruptedReopenIntents();
  Check(corrupt.size()==1 && !corrupt[0].problem.empty(),"Damaged intent was silently omitted");
  Throws([&]{recovery.ReviewInterruptedReopen(id);},"Damaged intent was admitted");
  Check(WaitForSingleObject(f.children.back(),0)==WAIT_TIMEOUT && GetProcessId(f.children.back())==live,
        "Rejected recovery touched a live game");
  recovery.DiscardInterruptedReopen(id);
  Check(recovery.InterruptedReopenIntents().empty() && !fs::exists(saved),"Explicit dismissal did not remove actionable intent");
  bool preserved=false;
  for (const auto& file:fs::directory_iterator(f.catalog/".locks"))
    if (file.path().filename().string().starts_with("reopen-dismissed-") && file.path().filename().string().ends_with(id+".bin"))
      preserved=true;
  Check(preserved,"Dismissal discarded damaged intent evidence");
  std::cout<<"Changed-session confirmation, protected transport, corrupt-intent rejection and preserve-first dismissal passed\n";
}
void ThirteenSessions() {
  Fixture f;
  f.Start(L" -ccm alt.toml -logFile custom.log", true);
  for (int i = 0; i < 12; ++i) {
    auto id = f.Profile(i);
    f.Start(L" -stfc-profile " + std::wstring(id.begin(), id.end()));
  }
  f.Wait(13);
  MaintenanceCoordinator c(f.catalog, f.game);
  Check(c.Plan().sessions.size() == 13, "All13 sessions were not shown");
  Check(std::count_if(c.Plan().sessions.begin(), c.Plan().sessions.end(),
                      [](const auto& s) { return s.profile_id.empty(); }) == 1,
        "Ordinary launch was not distinct");
  auto ordinary = std::find_if(c.Plan().sessions.begin(), c.Plan().sessions.end(),
                               [](const auto& s) { return s.profile_id.empty(); });
  Check(ordinary->working_directory == f.cwd &&
            ordinary->arguments == std::vector<std::string>({"-ccm", "alt.toml", "-logFile", "custom.log"}),
        "Ordinary config route was not preserved");
  c.SetReopen(false);
  auto case_plan = Json::parse(c.ExportPlan());
  const auto uppercase_executable = Utf8(f.game / "PRIME.EXE");
  case_plan["sessions"][0]["executable"] = uppercase_executable;
  c.ImportPlan(case_plan.dump());
  Check(Utf8(c.Plan().sessions[0].executable) == uppercase_executable, "Windows executable casing did not round-trip");
  auto unrelated = case_plan;
  unrelated["sessions"][0]["executable"] = Utf8(f.game / "other.exe");
  Throws([&] { c.ImportPlan(unrelated.dump()); }, "An unrelated executable entered the restart plan");
  c.Reserve();
  Throws([&] { InstallationLease blocked(f.catalog, f.game, false); }, "New admission crossed maintenance reservation");
  Throws(
      [&] {
        MaintenanceCoordinator second(f.catalog, f.game);
        second.Reserve();
      },
      "Second maintenance owner was admitted");
  InstallationLease authorized(f.catalog, f.game, false, false, c.Authorization());
  auto plan = Json::parse(c.ExportPlan());
  plan["sessions"][0]["arguments"] = Json::array({"-ccm", "changed.toml"});
  Throws([&] { c.ImportPlan(plan.dump()); }, "Confirmed restart targets changed");
  plan = Json::parse(c.ExportPlan());
  plan["sessions"][0]["processId"] = -1;
  Throws([&] { c.ImportPlan(plan.dump()); }, "Negative process ID was accepted");
  plan["sessions"][0]["processId"] = std::uint64_t{UINT32_MAX} + 1;
  Throws([&] { c.ImportPlan(plan.dump()); }, "Oversized process ID was accepted");
  auto duplicate = c.ExportPlan();
  duplicate.insert(1, "\"schema\":\"duplicate\",");
  Throws([&] { c.ImportPlan(duplicate); }, "Duplicate plan keys were accepted");
  Throws([&] { fs::rename(f.cwd, f.game / "changed-cwd"); }, "Captured cwd namespace changed while reserved");
  c.Close({}, nullptr, std::chrono::seconds(10));
  Check(c.Plan().phase == "stopped", "Thirteen sessions did not close");
  const auto events = f.CloseEvents();
  Check(events.size() == c.Plan().sessions.size(), "Close diagnostics lost or added target PIDs");
  for (const auto& session : c.Plan().sessions) {
    const auto& target = events.at(session.process_id);
    const auto& request = target.at("request");
    Check(target.contains("exited") && !target.contains("timeout") && request.at("enumOk") == true &&
              request.at("posted") > 0 && request.at("eligible") == request.at("posted"),
          "Normal close did not record successful posting and process exit");
    Check(std::ranges::any_of(request.at("windows"), [](const Json& w) {
      return w.at("visible") == true && w.at("owned") == false && w.at("posted") == true && !w.contains("error");
    }), "Successful WM_CLOSE lost its eligible window details");
  }
  std::cout << "13-session snapshot, ordinary routing, reservation and graceful close passed\n";
}
void OrdinaryRestartAndContinuation() {
  Fixture f;
  f.Start(L" -ccm alt.toml -logFile custom.log", true);
  f.Wait(1);
  MaintenanceCoordinator c(f.catalog, f.game);
  c.SetReopen(false);
  c.Reserve();
  auto auth = c.Authorization();
  c.Close({}, nullptr, std::chrono::seconds(10));
  c.SelectStoppedForReopen();
  Check(c.Plan().sessions[0].reopen, "Explicit stopped-session recovery did not override the prior no-reopen choice");
  bool applied = false;
  c.WithStoppedInstallation([&](const InstallationLease& lease) {
    Check(lease.Owns(), "No exclusive installation access");
    applied = true;
  });
  Check(applied, "Stopped callback did not run");
  MaintenanceCoordinator continuation(f.catalog, f.game);
  continuation.AdoptContinuation(auth);
  continuation.ImportPlan(c.ExportPlan());
  continuation.Restart();
  Check(continuation.Plan().sessions[0].phase == "started", "Ordinary restart was not admission-confirmed");
  auto pid = continuation.Plan().sessions[0].restarted_process_id;
  Check(pid != 0, "No restarted PID");
  f.children.push_back(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid));
  c.ImportPlan(continuation.ExportPlan());
  continuation.Restart({}, true);
  Check(continuation.Plan().sessions[0].restarted_process_id == pid, "Retry duplicated a healthy ordinary session");
  c.Release();
  Throws([&] { continuation.Restart({}, true); }, "Released maintenance authorization stayed usable");
  std::cout << "Stopped callback, authenticated continuation, ordinary restart and no-duplicate retry passed\n";
}
void ContinuationOwnsDurableProgress() {
  Fixture f;
  f.Start();
  f.Wait(1);
  MaintenanceCoordinator controller(f.catalog, f.game);
  Throws([&] { controller.ImportContinuationResult(controller.ExportPlan()); },
         "An unconfirmed controller accepted continuation results");
  controller.Reserve();
  controller.Close({}, nullptr, std::chrono::seconds(10));
  const auto stopped = controller.ExportPlan();
  const auto retained = [&] {
    std::map<fs::path, std::string> files;
    for (const auto& entry : fs::directory_iterator(f.catalog / ".locks")) {
      const auto name = entry.path().filename().string();
      if (!name.starts_with("reopen-") && !name.starts_with(".reopen-writing-"))
        continue;
      std::ifstream input(entry.path(), std::ios::binary);
      files.emplace(entry.path(), std::string(std::istreambuf_iterator<char>(input), {}));
    }
    return files;
  };
  const auto before_import = retained();
  controller.ImportPlan(stopped);
  Check(retained() != before_import, "General plan import stopped retaining durable progress");
  MaintenanceCoordinator continuation(f.catalog, f.game);
  continuation.AdoptContinuation(controller.Authorization());
  continuation.ImportPlan(stopped);
  Throws([&] { continuation.ImportContinuationResult(stopped); },
         "A continuation accepted the original controller's result-only operation");
  std::size_t reports = 0;
  continuation.Restart([&](const auto&) {
    f.TrackSessions();
    const auto snapshot = continuation.ExportPlan();
    const auto before = retained();
    Check(!before.empty(), "Continuation reported progress before retaining it");
    controller.ImportContinuationResult(snapshot);
    Check(controller.ExportPlan() == snapshot, "Controller did not display the continuation result");
    Check(retained() == before, "Displaying continuation progress rewrote its durable intent");
    controller.ImportContinuationResult(stopped); // A delayed pipe frame must not rewind recovery.
    Check(retained() == before, "A delayed controller snapshot rewound durable continuation progress");
    auto changed = Json::parse(snapshot);
    changed["sessions"][0]["label"] = "Different captured target";
    Throws([&] { controller.ImportContinuationResult(changed.dump()); },
           "Continuation results changed a confirmed restart target");
    Check(retained() == before, "A rejected result changed the retained continuation intent");
    controller.ImportContinuationResult(snapshot);
    ++reports;
  });
  Check(reports >= 3 && continuation.Plan().sessions[0].phase == "started",
        "Production continuation did not report its ordinary restart");
  const auto completed = retained();
  controller.ImportContinuationResult(stopped);
  Check(retained() == completed && controller.InterruptedReopenIntents().empty(),
        "A delayed result recreated an already completed recovery intent");
  controller.Release();
  Throws([&] { controller.ImportContinuationResult(continuation.ExportPlan()); },
         "A released controller accepted continuation results");
  std::cout << "Continuation alone retains progress; parent display, delayed results and rejected targets never rewrite it passed\n";
}
void OrdinaryActivityObservation() {
  Fixture f;
  (void)f.Call({{"operation", "ensure-default"}});
  const auto state = [&] { return f.Call({{"operation", "launcher-state"}, {"gameDirectory", Utf8(f.game)}}); };
  const auto wait = [&](const char* expected, std::string_view named = {}) {
    for (int i = 0; i < 100; ++i) {
      const auto reply = state();
      bool ready = named.empty();
      for (const auto& row : reply.at("profiles"))
        if (row.at("id").get_ref<const std::string&>() == named && row.at("activity") == "running") ready = true;
      if (reply.at("ordinaryActivity") == expected && ready) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    throw std::runtime_error("ordinary activity did not reflect the disposable process");
  };
  const auto stop = [&](DWORD pid) {
    const auto handle = f.children.back();
    Check(GetProcessId(handle) == pid && WaitForSingleObject(handle, 0) == WAIT_TIMEOUT,
          "disposable observation child identity changed");
    Check(TerminateProcess(handle, 0) && WaitForSingleObject(handle, 5000) == WAIT_OBJECT_0,
          "disposable observation child did not exit");
  };
  wait("stopped");
  for (const auto* arguments : {L"", L" --tracking_payload \"opaque -stfc-profile token\" --xsolla-locale en-US",
                                L" --future-client-switch value"}) {
    const auto pid = f.Start(arguments);
    wait("running");
    stop(pid);
    wait("stopped");
  }
  const auto id = f.Profile(77);
  const auto named = f.Start(L" -stfc-profile " + std::wstring(id.begin(), id.end()));
  wait("stopped", id);
  Check(ProfileRequestedByLiveProcess(id),"Global repair observation missed a live immutable profile request");
  stop(named);
  wait("stopped");
  Check(!ProfileRequestedByLiveProcess(id),"Global repair observation retained an exited request");
  Throws([&]{(void)ProfileRequestedByLiveProcess("invalid");},"Global repair observation accepted invalid ID");
  for (const auto& arguments : {std::wstring{L" --fixture raw -stfc-profile invalid"},
                                std::wstring{L" --tracking_payload \"-stfc-profile\" --xsolla-locale en-US"},
                                L" --fixture raw -stfc-profile " + std::wstring(id.begin(), id.end())}) {
    const auto pid = f.Start(arguments);
    wait("unavailable"); // Invalid or unadmitted named requests never become ordinary absence.
    stop(pid);
    wait("stopped");
  }
  const auto absent = f.root / "absent-catalog";
  Throws([&] { (void)ObserveInstallationSessions(absent, f.game); }, "absent catalog was implicitly initialized");
  Check(!fs::exists(absent), "read-only process observation created an absent catalog");
  const auto partial = f.root / "partial-catalog";
  fs::create_directories(partial / "profiles");
  Throws([&] { (void)ObserveInstallationSessions(partial, f.game); }, "partial catalog was implicitly initialized");
  Check(!fs::exists(partial / "archives") && !fs::exists(partial / ".locks"),
        "read-only process observation completed a partial catalog");
  Fixture other;
  const auto other_pid = other.Start();
  wait("stopped");
  Check(GetProcessId(other.children.back()) == other_pid, "other-installation fixture lost its identity");
  std::cout << "Ordinary observation: external start/exit, named-only, official/unknown args, unadmitted route, other installation and read-only catalog passed\n";
}
void OfficialLauncherRestart() {
  Fixture f;
  const auto payload = Utf8(fs::path(L"source=\u5e83\u544a banner & \"waffle\"; %20 C:\\end\\"));
  const std::vector<std::string> expected{
      "--tracking_payload", payload, "--xsolla-locale", "zh-Hant-TW", "-ccm", "alt.toml", "-logFile", "custom.log"};
  f.Start(L" --tracking_payload \"source=\u5e83\u544a banner & \\\"waffle\\\"; %20 C:\\end\\\\\" --xsolla-locale zh-Hant-TW"
          L" -ccm alt.toml -logFile custom.log", true);
  f.Wait(1);
  MaintenanceCoordinator c(f.catalog, f.game);
  Check(c.Plan().sessions.size() == 1 && c.Plan().sessions[0].profile_id.empty() &&
            c.Plan().sessions[0].arguments == expected && c.Plan().sessions[0].working_directory == f.cwd,
        "Official ordinary launch route was not captured exactly");
  const auto exported = c.ExportPlan();
  c.ImportPlan(exported);
  Check(c.Plan().sessions[0].arguments == expected, "Official arguments changed during plan round-trip");
  for (const auto& locale : {"en", "en-US", "es-419", "pt-BR", "en-US-u-ca-gregory", "en-x-a"}) {
    auto locale_plan = Json::parse(exported);
    locale_plan["sessions"][0]["arguments"][3] = locale;
    MaintenanceCoordinator imported(f.catalog, f.game);
    imported.ImportPlan(locale_plan.dump());
    Check(imported.Plan().sessions[0].arguments[3] == locale, "A supported locale did not round-trip unchanged");
  }
  for (const auto& invalid : std::vector<std::string>{"", std::string{"value\0tail", 10}, "value\rreturn",
                                                    "value\nbreak", std::string(4097, 'a')}) {
    auto invalid_plan = Json::parse(exported);
    invalid_plan["sessions"][0]["arguments"][1] = invalid;
    MaintenanceCoordinator imported(f.catalog, f.game);
    Throws([&] { imported.ImportPlan(invalid_plan.dump()); },
           "An empty, NUL, CR/LF or oversized tracking operand entered a restart plan");
  }
  auto named_plan = Json::parse(exported);
  const std::string named_id = "0123456789abcdef0123456789abcdef";
  named_plan["sessions"][0]["profileId"] = named_id;
  named_plan["sessions"][0]["arguments"] = Json::array({"-stfc-profile", named_id, "--tracking_payload", payload});
  MaintenanceCoordinator named_import(f.catalog, f.game);
  Throws([&] { named_import.ImportPlan(named_plan.dump()); },
         "Ordinary-only launcher flags entered a named restart plan");
  c.Reserve();
  const auto auth = c.Authorization();
  c.Close({}, nullptr, std::chrono::seconds(10));
  Check(c.Plan().phase == "stopped", "Official launcher session did not close normally");
  MaintenanceCoordinator continuation(f.catalog, f.game);
  continuation.AdoptContinuation(auth);
  continuation.ImportPlan(c.ExportPlan());
  continuation.Restart();
  const auto pid = continuation.Plan().sessions[0].restarted_process_id;
  Check(pid && continuation.Plan().sessions[0].phase == "started", "Official ordinary restart was not admitted");
  const auto child = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
  Check(child != nullptr, "Could not retain disposable ordinary replacement");
  f.children.push_back(child);
  MaintenanceCoordinator observed(f.catalog, f.game);
  Check(observed.Plan().sessions.size() == 1 && observed.Plan().sessions[0].arguments == expected &&
            observed.Plan().sessions[0].working_directory == f.cwd && observed.Plan().sessions[0].profile_id.empty(),
        "The replacement did not preserve exact official arguments and ordinary working directory");
  c.ImportPlan(continuation.ExportPlan());
  continuation.Restart({}, true);
  Check(continuation.Plan().sessions[0].restarted_process_id == pid, "Official restart retry duplicated its child");
  c.Release();
  std::cout << "Official launcher arguments, locale variants, continuation and exact ordinary restart passed\n";
}
void InvalidRoute() {
  const std::wstring payload = L"de305d54-75b4-431b-adb2-eb6b9e546014";
  const std::vector<std::wstring> invalid{
      L" -unknown value",
      L" --tracking_payload",
      L" --tracking_payload \"\"",
      L" --tracking_payload \"value\rreturn\"",
      L" --tracking_payload \"value\nbreak\"",
      L" --tracking_payload " + payload + L" --tracking_payload " + payload,
      L" --tracking_payload " + std::wstring(4097, L'a'),
      L" --xsolla-login-token synthetic-not-a-credential",
      L" --xsolla-common-payload synthetic-not-a-credential",
      L" --xsolla-locale",
      L" --xsolla-locale en --xsolla-locale fr",
      L" --xsolla-locale en--US",
      L" --xsolla-locale en-",
      L" --xsolla-locale en_US",
      L" --xsolla-locale en-a",
      L" --xsolla-locale en-a-b-ca",
      L" --xsolla-locale en-u-ca-U-nu",
      L" --xsolla-locale \"en & start\"",
      L" --xsolla-locale " + std::wstring(64, L'a'),
      L" --xsolla-locale en-aaaaaaaa-bbbbbbbb-cccccccc-dddddddd-eeeeeeee-ffffffff-gggggggg",
      L" --tracking_payload " + payload + L" --xsolla-locale en -ccm alt.toml -logFile custom.log -unknown value"};
  for (const auto& arguments : invalid) {
    Fixture f;
    const auto pid = f.Start(arguments);
    bool observed = false;
    for (int i = 0; i < 100; ++i) {
      MaintenanceCoordinator c(f.catalog, f.game);
      if (!c.Plan().sessions.empty()) {
        Check(c.Plan().sessions.size() == 1 && c.Plan().sessions[0].phase == "needs-attention",
              "An unsupported ordinary route was accepted");
        Check(c.Plan().sessions[0].arguments.empty(), "Unsupported raw arguments were retained");
        Throws([&] { c.Reserve(); }, "An unsupported route could reserve maintenance");
        Throws([&] { c.Close({}, nullptr, std::chrono::seconds(1)); }, "An unsupported route could close a process");
        bool applied = false;
        Throws([&] { c.WithStoppedInstallation([&](const InstallationLease&) { applied = true; }); },
               "An unsupported route entered installation work");
        Check(!applied, "An unsupported route invoked the stopped-installation callback");
        const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
        Check(process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT, "Invalid-route refusal closed the game");
        CloseHandle(process);
        observed = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Check(observed, "No invalid-route process observed");
  }
  std::cout << "Unknown, duplicate, missing, malformed and oversized official arguments block before closure/apply passed\n";
}
void CancelAndCloseTimeout() {
  Fixture f;
  SetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_IGNORE_CLOSE", L"1");
  const auto pid = f.Start(L" --tracking_payload synthetic-private-token");
  SetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_IGNORE_CLOSE", nullptr);
  f.Wait(1);
  MaintenanceCoordinator c(f.catalog, f.game);
  c.Reserve();
  std::atomic_bool cancel{true};
  c.Close({}, &cancel, std::chrono::seconds(1));
  Check(c.Plan().phase == "cancelled", "Pre-close cancellation was ignored");
  Throws([&] { c.WithStoppedInstallation([](const InstallationLease&) {}); },
         "Cancellation allowed installation while a session stayed live");
  Throws([&] { c.Close({}, nullptr, std::chrono::seconds(1)); },
         "A session ignoring normal close was accepted as stopped");
  auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
  Check(process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT, "Close timeout terminated the game");
  CloseHandle(process);
  const auto target = f.CloseEvents().at(pid);
  Check(target.at("request").at("posted") > 0 && target.contains("timeout") && !target.contains("exited"),
        "Ignored WM_CLOSE did not distinguish posting from timeout");
  std::cout << "Cancellation and close timeout preserve the live session passed\n";
}
void RejectedClosePost() {
  detail::CloseRequest request{123};
  request.enum_ok = true;
  const auto deny = [] { SetLastError(ERROR_ACCESS_DENIED); return FALSE; };
  request.Observe(true, false, deny);
  const auto failed = request.Details();
  Check(failed.at("eligible") == 1 && failed.at("posted") == 0 &&
            failed.at("windows").at(0).at("error") == ERROR_ACCESS_DENIED,
        "Rejected WM_CLOSE lost its Windows error");

  detail::CloseRequest many{123};
  for (std::size_t i = 0; i < many.windows.size(); ++i)
    many.Observe(false, false, [] { return TRUE; });
  many.Observe(true, false, deny);
  many.Observe(true, false, [] { return TRUE; });
  many.enum_error = ERROR_INVALID_HANDLE;
  const auto partial = many.Details();
  Check(partial.at("matched") == many.windows.size() + 2 && partial.at("windows").size() == many.windows.size() &&
            partial.at("eligible") == 2 && partial.at("posted") == 1 &&
            partial.at("firstPostError") == ERROR_ACCESS_DENIED && partial.at("enumError") == ERROR_INVALID_HANDLE,
        "Window sample cap changed delivery or lost aggregate errors");
}
void NoEligibleWindow() {
  Fixture f;
  std::ofstream(f.catalog / "session-close.log", std::ios::binary) << std::string(1024 * 1024, 'x');
  SetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_OWNED_ONLY", L"1");
  const auto pid = f.Start();
  SetEnvironmentVariableW(L"STFC_MAINTENANCE_FIXTURE_OWNED_ONLY", nullptr);
  f.Wait(1);
  MaintenanceCoordinator c(f.catalog, f.game);
  c.Reserve();
  Throws([&] { c.Close({}, nullptr, std::chrono::seconds(1)); }, "Hidden and owned windows allowed shutdown");
  const auto target = f.CloseEvents().at(pid);
  const auto& request = target.at("request");
  Check(target.contains("timeout") && request.at("enumOk") == true && request.at("matched") >= 2 &&
            request.at("visible") >= 1 && request.at("owned") >= 1 && request.at("eligible") == 0 &&
            request.at("posted") == 0, "Ineligible windows were mistaken for a delivery failure");
  bool hidden = false, owned = false;
  for (const auto& w : request.at("windows")) {
    Check(w.at("posted") == false && !w.contains("error"), "Skipped window recorded a posting attempt");
    hidden |= w.at("visible") == false && w.at("owned") == false;
    owned |= w.at("visible") == true && w.at("owned") == true;
  }
  Check(hidden && owned, "Hidden and owned windows were not distinguished");
}
void UnsafeCloseLog() {
  Fixture f;
  const auto other = f.root / "unrelated.txt";
  std::ofstream(other, std::ios::binary) << "preserve";
  fs::create_hard_link(other, f.catalog / "session-close.log");
  f.Start();
  f.Wait(1);
  MaintenanceCoordinator c(f.catalog, f.game);
  c.Reserve();
  c.Close({}, nullptr, std::chrono::seconds(10));
  std::ifstream input(other, std::ios::binary);
  const std::string contents{std::istreambuf_iterator<char>(input), {}};
  Check(c.Plan().phase == "stopped" && contents == "preserve", "Unsafe log blocked shutdown or changed its target");
}
void PlanCapacity() {
  MaintenancePlan plan;
  plan.game_directory = "C:/fixture";
  plan.physical_identity = "fixture";
  std::string operand;
  for (int i = 0; i != 2047; ++i)
    operand += "a\\";
  operand += "ab";
  for (int i = 0; i != 64; ++i) {
    MaintenanceSession row;
    row.process_id = 100 + i;
    row.started = 1000 + i;
    row.executable = plan.game_directory / "prime.exe";
    row.working_directory = plan.game_directory;
    row.label = "Ordinary login";
    row.arguments = {"-ccm", operand, "-logFile", operand};
    plan.sessions.push_back(std::move(row));
  }
  detail::CheckMaintenanceIntentCapacity(plan);
  Check(detail::SerializeMaintenancePlan(plan).size() < MaintenanceIntentByteLimit,
        "long supported intent unexpectedly oversized");
  plan.phase = "complete";
  for (auto& row : plan.sessions) {
    row.phase = "restarted";
    row.restarted_process_id = std::numeric_limits<std::uint32_t>::max();
    row.restarted_started = std::numeric_limits<std::uint64_t>::max();
    row.message = std::string(detail::MaintenanceDiagnosticByteLimit, '\x01');
  }
  detail::CheckMaintenanceIntentCapacity(plan);
  const auto progress = detail::SerializeMaintenancePlan(plan);
  Check(progress.size() > MaintenanceIntentByteLimit && progress.size() < MaintenanceSnapshotByteLimit,
        "result growth lost its reserved capacity");
  plan.sessions.resize(256, plan.sessions.front());
  Throws([&] { detail::CheckMaintenanceIntentCapacity(plan); }, "oversized immutable intent was admitted");
  for (auto& row : plan.sessions)
    row.arguments.clear();
  detail::CheckMaintenanceIntentCapacity(plan);
  Check(detail::SerializeMaintenancePlan(plan).size() < MaintenanceSnapshotByteLimit,
        "maximum bounded diagnostics exceed snapshot budget");
  const auto diagnostic = detail::MaintenanceDiagnostic(std::string(4094, 'x') + "\xe6\x98\x9f\xe6\x98\x9f");
  Check(diagnostic.size() <= detail::MaintenanceDiagnosticByteLimit &&
            Json::parse(Json(diagnostic).dump()).get<std::string>() == diagnostic,
        "diagnostic clipping broke UTF-8 or import bounds");
  std::cout << "Maintenance intent, result growth and diagnostic capacity passed\n";
}
} // namespace
int main(int argc, char** argv) {
  try {
    if (argc>1 && std::string_view(argv[1])=="--recovery-owner") return RecoveryOwner(argc,argv);
    if (Self().filename() == L"prime.exe")
      return FixtureMain(argc, argv);
    PlanCapacity();
    ThirteenSessions();
    OrdinaryRestartAndContinuation();
    ContinuationOwnsDurableProgress();
    OrdinaryActivityObservation();
    OfficialLauncherRestart();
    InvalidRoute();
    CancelAndCloseTimeout();
    RejectedClosePost();
    NoEligibleWindow();
    UnsafeCloseLog();
    std::cout << "Close diagnostics, skipped windows, rejected requests and safe log handling passed\n";
    InterruptedReopenRecovery();
    InterruptedReopenRejectsChangedState();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
