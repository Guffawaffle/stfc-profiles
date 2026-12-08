#pragma once

// The native picker/panel fixture supplies a catalog sink. Linking the real
// session presentation keeps reveal IPC real, but no session operation may be
// entered by these producer callbacks. Fail immediately if that boundary moves.
#include "stfc_profiles/windows_maintenance.h"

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
struct MaintenanceCoordinator::Impl { MaintenancePlan plan; };
MaintenanceCoordinator::MaintenanceCoordinator(const std::filesystem::path&, const std::filesystem::path&)
    : impl_(std::make_unique<Impl>()) {
  throw std::runtime_error("The panel fixture unexpectedly entered session coordination.");
}
MaintenanceCoordinator::~MaintenanceCoordinator() = default;
const MaintenancePlan& MaintenanceCoordinator::Plan() const noexcept { return impl_->plan; }
void MaintenanceCoordinator::Refresh() { throw std::runtime_error("Unexpected session refresh."); }
void MaintenanceCoordinator::SetReopen(bool) { throw std::runtime_error("Unexpected session reopen selection."); }
void MaintenanceCoordinator::SelectStoppedForReopen() { throw std::runtime_error("Unexpected session recovery."); }
std::vector<MaintenanceRecoveryIntent> MaintenanceCoordinator::InterruptedReopenIntents() const { throw std::runtime_error("Unexpected interrupted-session inspection."); }
void MaintenanceCoordinator::ReviewInterruptedReopen(std::string_view) { throw std::runtime_error("Unexpected interrupted-session review."); }
void MaintenanceCoordinator::ReserveReopenRecovery() { throw std::runtime_error("Unexpected interrupted-session reservation."); }
void MaintenanceCoordinator::DiscardInterruptedReopen(std::string_view) { throw std::runtime_error("Unexpected interrupted-session dismissal."); }
void MaintenanceCoordinator::Reserve() { throw std::runtime_error("Unexpected session reservation."); }
void MaintenanceCoordinator::Release() { throw std::runtime_error("Unexpected session release."); }
void MaintenanceCoordinator::Close(const MaintenanceProgress&, const std::atomic_bool*, std::chrono::seconds) {
  throw std::runtime_error("Unexpected session close.");
}
void MaintenanceCoordinator::WithStoppedInstallation(const std::function<void(const InstallationLease&)>&,
                                                     const MaintenanceProgress&) {
  throw std::runtime_error("Unexpected installation apply.");
}
void MaintenanceCoordinator::Restart(const MaintenanceProgress&, bool) {
  throw std::runtime_error("Unexpected session restart.");
}
} // namespace stfc::profiles
