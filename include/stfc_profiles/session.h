#pragma once

#include <filesystem>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace stfc::profiles {

// Stopped-profile repair exclusion. Unlike SessionLease this does not publish
// a live game session or require the installation to be launch-ready.
class ProfileRepairLease {
public:
  ProfileRepairLease(const std::filesystem::path& root, std::string_view id);
  ~ProfileRepairLease();
  ProfileRepairLease(ProfileRepairLease&&) noexcept;
  ProfileRepairLease& operator=(ProfileRepairLease&&) noexcept;
  ProfileRepairLease(const ProfileRepairLease&) = delete;
  ProfileRepairLease& operator=(const ProfileRepairLease&) = delete;
  const std::filesystem::path& Root() const;
  const std::filesystem::path& Directory() const;
  const std::string& Id() const;
  bool Owns() const noexcept;
private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Lifetime exclusion is rooted outside the active/archive directory. This
// lease validates catalog admission and publishes a verified process identity.
class SessionLease {
public:
  SessionLease(const std::filesystem::path& root, std::string_view id,
               std::string_view maintenance_authorization = {});
  ~SessionLease();
  SessionLease(SessionLease&&) noexcept;
  SessionLease& operator=(SessionLease&&) noexcept;
  SessionLease(const SessionLease&) = delete;
  SessionLease& operator=(const SessionLease&) = delete;

  const std::filesystem::path& Root() const;
  const std::filesystem::path& Directory() const;
  const std::string& Id() const;
  // Advisory display label captured from validated metadata at admission; not
  // an authenticated game-account identity or a mutable selection input.
  const std::string& DisplayName() const;
  bool Owns() const noexcept;
  bool PreferencesInitialized() const;
  void MarkReady();
  void MarkFailed(std::string_view reason);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Guardians may share an isolated browser. A catalog lifecycle mutation needs
// exclusive browser access, so account data cannot move under a live browser.
class BrowserLease {
public:
  BrowserLease(const std::filesystem::path& root, std::string_view id);
  ~BrowserLease();
  BrowserLease(BrowserLease&&) noexcept;
  BrowserLease& operator=(BrowserLease&&) noexcept;
  BrowserLease(const BrowserLease&) = delete;
  BrowserLease& operator=(const BrowserLease&) = delete;
  const std::filesystem::path& Root() const;
  const std::filesystem::path& Directory() const;
  const std::string& Id() const;
  bool Owns() const noexcept;
  // macOS publishes the stopped browser group's exact identity before resume.
  // Durable observation keeps lifecycle operations excluded if its guardian dies.
  void MarkBrowserStarted(std::uint32_t process_id);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace stfc::profiles
