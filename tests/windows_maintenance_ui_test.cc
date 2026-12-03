// Native view fixture with a disposable coordinator sink. No processes, game
// files, catalog or account data are inspected or changed by this fixture.
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/catalog.h"
#include <Windows.h>
#include <commctrl.h>
#include <atomic>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace stfc::profiles;
using namespace std::chrono_literals;
std::atomic_int accepted = 0, applies = 0, finalized = 0, starts = 0, retries = 0, reservations = 0;
std::atomic_int releases = 0;
std::atomic<DWORD> ui_thread = 0;
std::string fixture_mode;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Worker() { Require(GetCurrentThreadId() != ui_thread.load(), "operation ran on UI thread"); }
template<class Predicate> void Wait(Predicate&& predicate) {
  for (int attempt = 0; attempt != 400; ++attempt) {
    if (predicate()) return;
    std::this_thread::sleep_for(20ms);
  }
  throw std::runtime_error("native view fixture timed out");
}
std::wstring Text(HWND control) {
  std::wstring text(2048, L'\0');
  text.resize(GetWindowTextW(control, text.data(), static_cast<int>(text.size())));
  return text;
}
HWND FixtureWindow() {
  for (auto window = GetTopWindow(nullptr); window; window = GetNextWindow(window, GW_HWNDNEXT)) {
    DWORD process = 0; GetWindowThreadProcessId(window, &process);
    wchar_t name[80]{}; GetClassNameW(window, name, 80);
    if (process == GetCurrentProcessId() && std::wstring_view(name) == L"STFCProfilesMaintenanceV1") return window;
  }
  return nullptr;
}
} // namespace

namespace stfc::profiles {
struct InstallationLease::Impl {};
InstallationLease::InstallationLease(const std::filesystem::path&, const std::filesystem::path&, bool, bool, std::string_view)
    : impl_(std::make_unique<Impl>()) {}
InstallationLease::~InstallationLease() = default;
struct MaintenanceCoordinator::Impl { MaintenancePlan plan; bool reserved = false; };
MaintenanceCoordinator::MaintenanceCoordinator(const std::filesystem::path&, const std::filesystem::path& game)
    : impl_(std::make_unique<Impl>()) {
  Worker(); impl_->plan.game_directory = game; impl_->plan.physical_identity = "fixture-installation";
  for (std::uint32_t index = 0; index != 13; ++index) {
    MaintenanceSession session; session.process_id = 100 + index; session.started = 1000 + index;
    session.executable = game / "prime.exe"; session.working_directory = game;
    session.label = index ? "Profile " + std::to_string(index) : "Ordinary login";
    if (index) session.profile_id = std::string(31, '0') + "123456789abcd"[index - 1];
    impl_->plan.sessions.push_back(std::move(session));
  }
}
MaintenanceCoordinator::~MaintenanceCoordinator() = default;
const MaintenancePlan& MaintenanceCoordinator::Plan() const noexcept { return impl_->plan; }
void MaintenanceCoordinator::Refresh() { Worker(); }
void MaintenanceCoordinator::SetReopen(bool reopen) {
  Worker(); for (auto& session : impl_->plan.sessions) session.reopen = reopen;
}
void MaintenanceCoordinator::SelectStoppedForReopen() {
  Worker(); for (auto& session : impl_->plan.sessions)
    if (session.phase == "stopped") session.reopen = true;
}
void MaintenanceCoordinator::Reserve() {
  Worker(); Require(!impl_->reserved, "view reserved twice"); impl_->reserved = true; ++reservations;
}
void MaintenanceCoordinator::Release() {
  Worker(); Require(impl_->reserved, "view released without an owned operation");
  impl_->reserved = false; ++releases;
}
void MaintenanceCoordinator::Close(const MaintenanceProgress& report, const std::atomic_bool*, std::chrono::seconds) {
  Worker(); Require(accepted == 1, "session close happened before producer acceptance");
  impl_->plan.phase = "closing";
  for (auto& session : impl_->plan.sessions) {
    if (fixture_mode == "partial-close-failure" && session.process_id == 103) {
      session.phase = "close-failed"; throw std::runtime_error("Synthetic close timeout");
    }
    session.phase = "stopped"; if (report) report(impl_->plan);
  }
}
void MaintenanceCoordinator::WithStoppedInstallation(const std::function<void(const InstallationLease&)>& action,
    const MaintenanceProgress& report) {
  Worker();
  for (const auto& session : impl_->plan.sessions) Require(session.phase == "stopped", "apply preceded complete close");
  impl_->plan.phase = "applying"; if (report) report(impl_->plan);
  InstallationLease lease({}, {}, true); action(lease);
}
void MaintenanceCoordinator::Restart(const MaintenanceProgress& report, bool failed_only) {
  Worker(); impl_->plan.phase = "restarting";
  if (failed_only) ++retries;
  for (auto& session : impl_->plan.sessions) {
    if (!session.reopen) continue;
    if (failed_only && session.phase != "restart-failed") continue;
    if (!failed_only && session.phase != "stopped" && session.phase != "restart-failed") continue;
    if (!failed_only && session.process_id == 105) { session.phase = "restart-failed"; session.message = "Synthetic launch failure"; }
    else { session.phase = "restarted"; session.message.clear(); session.restarted_process_id = 1000 + session.process_id; ++starts; }
    if (report) report(impl_->plan);
  }
  impl_->plan.phase = failed_only ? "complete" : "restart-failed";
  if (fixture_mode == "continuation-loss") {
    // A final response was lost after progress reported live children. The view
    // must preserve that progress and never retry from the owner's stale plan.
    for (auto& session : impl_->plan.sessions) session.phase = "stopped";
  }
}
} // namespace stfc::profiles

int main(int argc, char** argv) try {
  const std::string mode = argc == 2 ? argv[1] : "update-retry";
  fixture_mode = mode;
  ui_thread = GetCurrentThreadId();
  WindowsMaintenanceOptions options; options.update = true; options.target_label = "fixture";
  options.accepted = [&](const MaintenancePlan& plan, bool reopen) {
    Worker(); Require(plan.sessions.size() == 13 && reopen == !mode.starts_with("no-reopen"), "acceptance did not receive captured mixed session plan");
    ++accepted;
    if (mode == "acceptance-failure") throw std::runtime_error("Synthetic handoff refusal");
  };
  options.apply = [&](const InstallationLease&) {
    Worker(); ++applies;
    if (mode == "no-reopen-apply-failure") throw std::runtime_error("Synthetic apply refusal");
  };
  options.after_apply = [&](MaintenanceCoordinator&, const MaintenanceProgress&) { Worker(); ++finalized; };
  options.restart = [&](MaintenanceCoordinator& coordinator, const MaintenanceProgress& report, bool failed_only) {
    Worker(); coordinator.Restart(report, failed_only);
    if (mode == "continuation-loss") throw CatalogError("maintenance_continuation_lost", "Synthetic continuation loss");
  };
  auto controller = std::async(std::launch::async, [&] {
    HWND window = nullptr;
    try {
    Wait([&] { window = FixtureWindow(); return window && GetDlgItem(window, 206); });
    const auto action = GetDlgItem(window, 206);
    Wait([&] { return IsWindowEnabled(action) && Text(action) == L"Update and restart 13"; });
    Require(SendMessageW(GetDlgItem(window, 201), LVM_GETITEMCOUNT, 0, 0) == 13, "list did not display thirteen sessions");
    Require(Text(GetDlgItem(window, 202)).find(L"12 profiles + 1 ordinary") != std::wstring::npos,
        "summary did not include the ordinary session");
    Require(Text(action) == L"Update and restart 13", "confirmation did not disclose total affected sessions");
    if (mode == "cancel") { SendMessageW(GetDlgItem(window, 207), BM_CLICK, 0, 0); return; }
    if (mode.starts_with("no-reopen")) {
      SendMessageW(GetDlgItem(window, 205), BM_SETCHECK, BST_UNCHECKED, 0);
      SendMessageW(window, WM_COMMAND, 205, reinterpret_cast<LPARAM>(GetDlgItem(window, 205)));
      Require(Text(action) == L"Close sessions and update", "unchecked reopen kept a restart promise");
    }
    SendMessageW(action, BM_CLICK, 0, 0);
    if (mode == "acceptance-failure") {
      Wait([&] { return Text(GetDlgItem(window, 204)).empty() && Text(GetDlgItem(window, 203)).find(L"Synthetic handoff refusal") != std::wstring::npos; });
      Require(!IsWindowEnabled(action), "failed acceptance allowed another authenticated handoff");
      Require(applies == 0 && starts == 0, "failed acceptance continued operation");
    } else if (mode == "continuation-loss") {
      Wait([&] { return IsWindowEnabled(GetDlgItem(window, 207)) && Text(GetDlgItem(window, 203)).find(L"Synthetic continuation loss") != std::wstring::npos; });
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
    } else if (mode == "no-reopen") {
      Wait([&] { return IsWindowEnabled(GetDlgItem(window, 207)) && Text(GetDlgItem(window, 207)) == L"Close"; });
      Require(applies == 1 && finalized == 1 && starts == 0, "unchecked reopen suppressed finalization or launched games");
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
      Wait([&] { return Text(GetDlgItem(window, 207)) == L"Close" && IsWindowEnabled(GetDlgItem(window, 207)) && starts == 13; });
      Require(retries == 1 && applies == 1 && finalized == 1 && reservations == 1,
          "retry repeated install, finalization or reservation");
      Require(!IsWindowEnabled(action), "completed retry remained launchable");
    }
    SendMessageW(GetDlgItem(window, 207), BM_CLICK, 0, 0);
    } catch (...) { if (window) PostMessageW(window, WM_CLOSE, 0, 0); throw; }
  });
  const auto result = ShowWindowsMaintenance(L"C:/fixture/catalog", L"C:/fixture/game", options);
  controller.get();
  if (mode == "cancel") Require(!result.accepted && !result.completed && reservations == 0 && applies == 0,
      "cancelling preview mutated maintenance state");
  else if (mode == "acceptance-failure") Require(result.accepted && !result.completed && !result.error.empty(),
      "handoff refusal was not reported");
  else if (mode == "partial-close-failure" || mode == "no-reopen-apply-failure") Require(result.accepted && !result.applied && result.completed,
      "partial close restoration was not reported separately from apply");
  else if (mode == "continuation-loss") Require(result.accepted && result.applied && !result.completed
      && result.plan.sessions[0].phase == "restarted", "lost continuation did not retain last reported progress");
  else Require(result.accepted && result.applied && result.completed && result.error.empty(), "successful retry did not complete");
  Require(releases == (result.completed ? 1 : 0), "view retained a successful reservation or released failed work");
  std::cout << "Native maintenance view passed: " << mode << '\n';
  return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
