#include "../src/maintenance_plan.h"
#include <Windows.h>
#include <limits>
#include <algorithm>
#include <fstream>
#include <iostream>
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
    Check(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                         (ordinary_cwd ? cwd : game).c_str(), &startup, &child),
          "Fixture did not start");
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
};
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
  stop(named);
  wait("stopped");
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
  const auto pid = f.Start();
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
  std::cout << "Cancellation and close timeout preserve the live session passed\n";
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
    if (Self().filename() == L"prime.exe")
      return FixtureMain(argc, argv);
    PlanCapacity();
    ThirteenSessions();
    OrdinaryRestartAndContinuation();
    OrdinaryActivityObservation();
    OfficialLauncherRestart();
    InvalidRoute();
    CancelAndCloseTimeout();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
