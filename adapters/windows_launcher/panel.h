#pragma once
#include "stfc_profiles/windows_maintenance.h"
#include "stfc_profiles/windows_maintenance_panel.h"
#include <memory>

namespace stfc::profiles::windows_ui {
class MaintenancePanel {
public:
  MaintenancePanel(HWND parent, const std::filesystem::path &game, const WindowsMaintenancePanelOptions &options,
                   const WindowsLauncherAppearance &appearance, std::function<void()> changed = {},
                   std::function<void()> close = {});
  ~MaintenancePanel();
  HWND Window() const noexcept;
  bool Busy() const noexcept;
  bool Reading() const noexcept;
  void RequestClose();
  void ExternalBusy(bool busy);
  void Place(RECT bounds, UINT dpi);
  void Fit();
  bool Translate(MSG &message);
  void Presentation(WindowsMaintenancePresentation *presentation);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace stfc::profiles::windows_ui
