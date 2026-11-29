#include "stfc_profiles/profile_label.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace stfc::profiles;
namespace {
namespace fs = std::filesystem;
constexpr std::string_view kId = "0123456789abcdef0123456789abcdef";
constexpr std::string_view kOtherId = "fedcba9876543210fedcba9876543210";
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class Action> void Throws(Action action, const char* message) {
  try { action(); } catch (const std::exception&) { return; }
  throw std::runtime_error(message);
}
struct Fixture {
  fs::path root;
  Fixture() {
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    root = fs::temp_directory_path() / ("stfc-profile-label-test-" + std::to_string(nonce));
    Check(fs::create_directory(root), "could not create disposable label fixture");
  }
  ~Fixture() {
    // All fixtures are direct children. Never recurse or follow a test link.
    std::error_code error;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error))
      fs::remove(it->path(), error);
    fs::remove(root, error);
  }
};
void Write(const fs::path& path, std::string_view bytes) {
  std::ofstream file(path, std::ios::binary);
  Check(bool(file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()))), "could not write fixture");
}
std::string Read(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  Check(bool(file), "could not read fixture");
  return {std::istreambuf_iterator<char>(file), {}};
}
void Names() {
  Check(ProfileLabelFilename("Quasel") == "Profile - Quasel.txt", "ordinary label must stay readable");
  const auto unsafe = ProfileLabelFilename("../A\\B:C?*<>|\"");
  const auto name = unsafe.string();
  Check(unsafe == unsafe.filename() && name.find_first_of("/\\:*?<>|\"") == name.npos,
        "unsafe display name escaped its single filename component");
  Check(ProfileLabelFilename("A/B") != ProfileLabelFilename("A:B"), "sanitized names collided");
  const std::string unicode = "\xe5\x90\x8d\xe5\xad\x97\xf0\x9f\x9a\x80";
  const auto expected = fs::u8path("Profile - " + unicode + ".txt");
  Check(ProfileLabelFilename(unicode) == expected, "ordinary Unicode spelling changed");
  Check(ProfileLabelFilename("A\xe2\x80\xae" "B") != fs::u8path("Profile - A\xe2\x80\xae" "B.txt"),
        "bidirectional control remained in the filename");
  Check(ProfileLabelFilename("A\xc2\x85" "B") != fs::u8path("Profile - A\xc2\x85" "B.txt"),
        "Unicode control remained in the filename");
  std::string long_unicode;
  for (int i = 0; i < 48; ++i) long_unicode += "\xf0\x9f\x9a\x80";
  Check(ProfileLabelFilename(long_unicode).u8string().size() < 255, "Unicode filename exceeded component limit");
  Check(ProfileLabelFilename(std::string(48, 'x')).filename() == ProfileLabelFilename(std::string(48, 'x')),
        "maximum supported name was rejected");
  for (const auto& invalid : {std::string{}, std::string(" "), std::string(49, 'x'), std::string("bad\nname"),
       std::string("bad\0name", 8), std::string("\xc0\xaf"), std::string("\xed\xa0\x80"),
       std::string("\xf4\x90\x80\x80"), std::string("\xe2\x82")})
    Throws([&] { (void)ProfileLabelFilename(invalid); }, "malformed or out-of-bounds name was accepted");
}
void CreateAndRename() {
  Fixture fixture;
  Write(fixture.root / "config.toml", "persistent config\n");
  Write(fixture.root / "runtime.toml", "persistent runtime\n");
  Write(fixture.root / "preferences.bin", "synthetic preference sentinel\n");
  const auto first = fixture.root / ProfileLabelFilename("Quasel");
  auto result = UpdateProfileLabel(fixture.root, kId, "Quasel");
  Check(result.changed && result.warning.empty(), "first label did not create successfully");
  const auto bytes = Read(first);
  const auto data = nlohmann::json::parse(bytes);
  Check(data["displayName"] == "Quasel" && data["profileId"].get<std::string>() == std::string(kId),
        "label lost exact name or immutable ID");
  result = UpdateProfileLabel(fixture.root, kOtherId, "Quasel");
  Check(!result.changed && !result.warning.empty() && Read(first) == bytes, "label ID ownership was not checked");
  const auto modified = fs::last_write_time(first);
  result = UpdateProfileLabel(fixture.root, kId, "Quasel");
  Check(!result.changed && result.warning.empty() && fs::last_write_time(first) == modified,
        "repeat reconciliation rewrote a matching label");
  result = UpdateProfileLabel(fixture.root, kId, "Next Name", "Quasel");
  Check(result.changed && result.warning.empty() && !fs::exists(first), "rename did not retire the exact old label");
  const auto next = fixture.root / ProfileLabelFilename("Next Name");
  Check(nlohmann::json::parse(Read(next))["displayName"] == "Next Name", "renamed label lost its exact name");
  result = UpdateProfileLabel(fixture.root, kId, "Next Name", "Quasel");
  Check(!result.changed && result.warning.empty(), "missing previous label broke idempotence");
  Check(Read(fixture.root / "config.toml") == "persistent config\n"
        && Read(fixture.root / "runtime.toml") == "persistent runtime\n"
        && Read(fixture.root / "preferences.bin") == "synthetic preference sentinel\n",
        "label update changed configuration or preferences");
  const auto case_name = fixture.root / ProfileLabelFilename("NEXT NAME");
  const bool case_alias = fs::exists(case_name);
  result = UpdateProfileLabel(fixture.root, kId, "NEXT NAME", "Next Name");
  if (case_alias)
    Check(!result.changed && !result.warning.empty() && Read(next) == Read(case_name),
          "case-insensitive collision did not preserve the existing label with a warning");
  else Check(result.changed && result.warning.empty() && !fs::exists(next), "case-sensitive rename failed");
}
void ForeignFiles() {
  Fixture fixture;
  const auto occupied = fixture.root / ProfileLabelFilename("Quasel");
  Write(occupied, "a user's unrelated file\n");
  auto result = UpdateProfileLabel(fixture.root, kId, "Quasel");
  Check(!result.changed && !result.warning.empty() && Read(occupied) == "a user's unrelated file\n",
        "foreign destination was overwritten");
  result = UpdateProfileLabel(fixture.root, kId, "New", "Quasel");
  Check(result.changed && !result.warning.empty() && Read(occupied) == "a user's unrelated file\n"
        && fs::exists(fixture.root / ProfileLabelFilename("New")),
        "foreign prior file was removed or new label was lost");
  Write(fixture.root / "unrelated.txt", "keep me");
  result = UpdateProfileLabel(fixture.root, kId, "Elsewhere", "New");
  Check(result.warning.empty() && Read(fixture.root / "unrelated.txt") == "keep me", "update scanned or removed unrelated files");
  const auto wrong_name = fixture.root / ProfileLabelFilename("Wrong");
  fs::rename(fixture.root / ProfileLabelFilename("Elsewhere"), wrong_name);
  const auto wrong_bytes = Read(wrong_name);
  result = UpdateProfileLabel(fixture.root, kId, "Wrong");
  Check(!result.changed && !result.warning.empty() && Read(wrong_name) == wrong_bytes,
        "contents were accepted under an unrelated filename");
  Write(wrong_name, std::string(1025, 'x'));
  result = UpdateProfileLabel(fixture.root, kId, "Wrong");
  Check(!result.changed && !result.warning.empty() && fs::file_size(wrong_name) == 1025, "oversized label was overwritten");
  Check(!UpdateProfileLabel(fixture.root, "invalid", "No").warning.empty(), "invalid ID was accepted");
  Check(!UpdateProfileLabel(fixture.root / "missing", kId, "No").warning.empty()
        && !fs::exists(fixture.root / "missing"), "label update created missing catalog directories");
}
void LinksAndDirectories() {
  Fixture fixture;
  const auto target = fixture.root / "unrelated.txt";
  Write(target, "keep outside target unchanged");
  const auto linked = fixture.root / ProfileLabelFilename("Linked");
  fs::create_hard_link(target, linked);
  auto result = UpdateProfileLabel(fixture.root, kId, "Linked");
  Check(!result.changed && !result.warning.empty() && Read(target) == "keep outside target unchanged",
        "hardlinked label was accepted or overwritten");
  const auto directory = fixture.root / ProfileLabelFilename("Directory");
  fs::create_directory(directory);
  result = UpdateProfileLabel(fixture.root, kId, "Directory");
  Check(!result.changed && !result.warning.empty() && fs::is_directory(directory), "label directory was replaced");
  const auto symlink = fixture.root / ProfileLabelFilename("Symlink");
  std::error_code error;
  fs::create_symlink(target, symlink, error);
  if (!error) {
    result = UpdateProfileLabel(fixture.root, kId, "Symlink");
    Check(!result.changed && !result.warning.empty() && fs::is_symlink(fs::symlink_status(symlink))
          && Read(target) == "keep outside target unchanged", "destination symlink was followed or replaced");
    result = UpdateProfileLabel(fixture.root, kId, "New", "Symlink");
    Check(result.changed && !result.warning.empty() && fs::is_symlink(fs::symlink_status(symlink)),
          "previous symlink was deleted");
  } else std::cout << "symlink fixture unavailable: " << error.message() << '\n';
  const auto dir_link = fixture.root / "directory-link";
  fs::create_directory_symlink(directory, dir_link, error);
  if (!error) {
    result = UpdateProfileLabel(dir_link, kId, "No");
    Check(!result.changed && !result.warning.empty() && fs::is_empty(directory), "directory symlink was followed");
  }
}
} // namespace
int main() {
  try {
    Names(); CreateAndRename(); ForeignFiles(); LinksAndDirectories();
    std::cout << "profile label tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "profile label tests failed: " << error.what() << '\n';
    return 1;
  }
}
