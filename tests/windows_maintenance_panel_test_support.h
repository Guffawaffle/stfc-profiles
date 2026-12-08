#pragma once

// The native picker/panel fixture supplies a catalog sink. Linking the real
// session presentation keeps reveal IPC real, but no session operation may be
// entered by these producer callbacks. Fail immediately if that boundary moves.
#include "stfc_profiles/windows_maintenance.h"
#include <atomic>
#include <mutex>
#include <stdexcept>

namespace panel_session_fixture {
// Opt-in for isolated recovery-wizard children only. All ordinary panel cases
// keep the original deny-all coordinator sink below.
inline std::atomic_bool enabled = false, corrupt = false, reserved = false;
inline std::atomic_int inspections = 0, reviews = 0, reservations = 0,
                       restarts = 0, releases = 0, dismissals = 0,
                       closes = 0, applies = 0;
inline constexpr char intent_id[] = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";
inline constexpr char intent_bytes[] = "synthetic unreadable intent bytes: preserve exactly";
inline std::mutex state_mutex;
inline std::string selected_id, active_bytes, retained_bytes;
inline std::filesystem::path expected_game;
inline stfc::profiles::MaintenancePlan final_plan;
inline void Require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
inline void Reset(bool unreadable, const std::filesystem::path& game) {
  enabled = true; corrupt = unreadable; reserved = false;
  inspections = 0; reviews = 0; reservations = 0; restarts = 0;
  releases = 0; dismissals = 0; closes = 0; applies = 0;
  std::lock_guard lock(state_mutex);
  selected_id.clear(); active_bytes = intent_bytes; retained_bytes.clear(); final_plan = {};
  expected_game = game;
}
inline void Select(std::string_view id) {
  Require(enabled && id == intent_id, "Recovery selected a different synthetic intent.");
  std::lock_guard lock(state_mutex); selected_id = id;
}
} // namespace panel_session_fixture

namespace stfc::profiles {
std::filesystem::path DefaultCatalogRoot() { return L"C:/fixture/catalog"; }
struct InstallationLease::Impl {};
InstallationLease::InstallationLease(const std::filesystem::path&, const std::filesystem::path&, bool, bool,
                                     std::string_view)
    : impl_(std::make_unique<Impl>()) {
  throw std::runtime_error("The panel fixture unexpectedly entered installation custody.");
}
InstallationLease::~InstallationLease() = default;
const std::string& InstallationLease::PhysicalIdentity() const {
  static const std::string identity = "panel-fixture";
  return identity;
}
struct MaintenanceCoordinator::Impl { MaintenancePlan plan; bool reviewed = false; };
MaintenanceCoordinator::MaintenanceCoordinator(const std::filesystem::path& root, const std::filesystem::path& game)
    : impl_(std::make_unique<Impl>()) {
  if (!panel_session_fixture::enabled)
    throw std::runtime_error("The panel fixture unexpectedly entered session coordination.");
  panel_session_fixture::Require(root == DefaultCatalogRoot() && game == panel_session_fixture::expected_game,
                                "Session recovery selected a real or unintended installation.");
  impl_->plan.game_directory = game;
  impl_->plan.physical_identity = "fixture-installation";
}
MaintenanceCoordinator::~MaintenanceCoordinator() = default;
const MaintenancePlan& MaintenanceCoordinator::Plan() const noexcept { return impl_->plan; }
void MaintenanceCoordinator::Refresh() { throw std::runtime_error("Unexpected session refresh."); }
void MaintenanceCoordinator::SetReopen(bool) { throw std::runtime_error("Unexpected session reopen selection."); }
void MaintenanceCoordinator::SelectStoppedForReopen() { throw std::runtime_error("Unexpected session recovery."); }
std::vector<MaintenanceRecoveryIntent> MaintenanceCoordinator::InterruptedReopenIntents() const {
  panel_session_fixture::Require(panel_session_fixture::enabled, "Unexpected interrupted-session inspection.");
  ++panel_session_fixture::inspections;
  return {{panel_session_fixture::intent_id, panel_session_fixture::corrupt ? "unreadable" : "reopen-needed",
           panel_session_fixture::corrupt ? "Fixture protected intent cannot be authenticated." : "", 2}};
}
void MaintenanceCoordinator::ReviewInterruptedReopen(std::string_view id) {
  panel_session_fixture::Select(id);
  panel_session_fixture::Require(!panel_session_fixture::corrupt, "Unreadable intent was offered for reopening.");
  ++panel_session_fixture::reviews;
  impl_->reviewed = true;
  impl_->plan.recovery_id = std::string(id);
  MaintenanceSession successful, stopped;
  successful.label = "Fixture already reopened"; successful.phase = "ready";
  successful.restarted_process_id = 4242; successful.restarted_started = 42001;
  stopped.label = "Fixture stopped profile"; stopped.phase = "stopped";
  impl_->plan.sessions = {successful, stopped};
}
void MaintenanceCoordinator::ReserveReopenRecovery() {
  panel_session_fixture::Require(panel_session_fixture::enabled && impl_->reviewed
                                    && !panel_session_fixture::reserved.exchange(true),
                                "Reopening did not obtain a fresh reviewed reservation.");
  ++panel_session_fixture::reservations;
}
void MaintenanceCoordinator::DiscardInterruptedReopen(std::string_view id) {
  panel_session_fixture::Select(id);
  panel_session_fixture::Require(!panel_session_fixture::reserved,
                                "Discard reused a live reopen reservation.");
  std::lock_guard lock(panel_session_fixture::state_mutex);
  panel_session_fixture::Require(panel_session_fixture::active_bytes == panel_session_fixture::intent_bytes,
                                "Synthetic intent changed before explicit dismissal.");
  panel_session_fixture::retained_bytes = panel_session_fixture::active_bytes;
  panel_session_fixture::active_bytes.clear();
  ++panel_session_fixture::dismissals;
}
void MaintenanceCoordinator::Reserve() { throw std::runtime_error("Unexpected session reservation."); }
void MaintenanceCoordinator::Release() {
  panel_session_fixture::Require(panel_session_fixture::enabled && panel_session_fixture::reserved.exchange(false),
                                "Unexpected session release.");
  ++panel_session_fixture::releases;
}
void MaintenanceCoordinator::Close(const MaintenanceProgress&, const std::atomic_bool*, std::chrono::seconds) {
  ++panel_session_fixture::closes;
  throw std::runtime_error("Unexpected session close.");
}
void MaintenanceCoordinator::WithStoppedInstallation(const std::function<void(const InstallationLease&)>&,
                                                     const MaintenanceProgress&) {
  ++panel_session_fixture::applies;
  throw std::runtime_error("Unexpected installation apply.");
}
void MaintenanceCoordinator::Restart(const MaintenanceProgress& progress, bool) {
  panel_session_fixture::Require(panel_session_fixture::enabled && panel_session_fixture::reserved
                                    && impl_->reviewed && impl_->plan.sessions.size() == 2,
                                "Unexpected session restart.");
  ++panel_session_fixture::restarts;
  auto& failed = impl_->plan.sessions.at(1);
  failed.phase = "restart-failed";
  failed.message = "Fixture runtime admission refused this stopped member.";
  {
    std::lock_guard lock(panel_session_fixture::state_mutex);
    panel_session_fixture::final_plan = impl_->plan;
  }
  if (progress) progress(impl_->plan);
}
} // namespace stfc::profiles
