#include "stfc_profiles/profile_label.h"
#include "stfc_profiles/identity.h"
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#if _WIN32
#include <Windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace stfc::profiles {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr std::size_t kLabelLimit = 1024;
constexpr std::string_view kLabelType = "stfc-profile-display-label";

[[noreturn]] void LabelFailure(const char* reason) { throw std::runtime_error(reason); }

// Catalog names already pass the JSON serializer's strict UTF-8 check. Reuse
// that check for direct helper callers, then inspect scalars only for filenames.
std::string SafeName(std::string_view name)
{
  if (name.empty() || name.size() > 192) LabelFailure("Profile label name must contain 1 to 48 characters.");
  try { (void)Json(name).dump(); }
  catch (const Json::exception&) { LabelFailure("Profile label name is not valid UTF-8."); }
  std::string safe;
  std::size_t scalars = 0;
  bool changed = false;
  for (std::size_t i = 0; i < name.size();) {
    const auto first = static_cast<unsigned char>(name[i]);
    std::size_t length = 0;
    std::uint32_t scalar = 0;
    if (first < 0x80) { length = 1; scalar = first; }
    else if (first < 0xe0) { length = 2; scalar = first & 0x1f; }
    else if (first < 0xf0) { length = 3; scalar = first & 0x0f; }
    else { length = 4; scalar = first & 0x07; }
    for (std::size_t j = 1; j < length; ++j) {
      const auto next = static_cast<unsigned char>(name[i + j]);
      scalar = (scalar << 6) | (next & 0x3f);
    }
    if (++scalars > 48) LabelFailure("Profile label name must contain 1 to 48 characters.");
    if (scalar < 32 || scalar == 127) LabelFailure("Profile label names cannot contain control characters.");
    const bool unsafe = (scalar < 128 && std::string_view("/\\:*?\"<>|").find(static_cast<char>(scalar)) != std::string_view::npos)
        || (scalar >= 0x80 && scalar <= 0x9f) || (scalar >= 0x200b && scalar <= 0x200f)
        || (scalar >= 0x2028 && scalar <= 0x202e) || (scalar >= 0x2066 && scalar <= 0x2069) || scalar == 0xfeff;
    const auto part = unsafe ? std::string_view("_") : name.substr(i, length);
    if (safe.size() + part.size() <= 160) safe.append(part);
    else changed = true;
    changed = changed || unsafe;
    i += length;
  }
  if (name.find_first_not_of(' ') == name.npos) LabelFailure("Provide a profile display name for its label.");
  if (changed) {
    // A stable filename discriminator, not an ownership or authentication check.
    std::uint64_t fingerprint = 14695981039346656037ull;
    for (const unsigned char byte : name) { fingerprint ^= byte; fingerprint *= 1099511628211ull; }
    constexpr char hex[] = "0123456789abcdef";
    std::array<char, 16> suffix{};
    for (std::size_t i = 0; i < suffix.size(); ++i) suffix[15 - i] = hex[(fingerprint >> (4 * i)) & 15];
    safe += " [";
    safe.append(suffix.data(), suffix.size());
    safe += ']';
  }
  return safe;
}

std::string LabelBytes(std::string_view id, std::string_view name)
{
  return Json{{"type", kLabelType}, {"schemaVersion", 1}, {"profileId", id}, {"displayName", name},
              {"note", "Display only; metadata.json owns the profile name and identity."}}.dump(2) + "\n";
}

// A directory handle pins the selected leaf for this small operation. The
// catalog lifecycle lock remains the owner of serialization with other writers.
class LabelDirectory {
public:
  explicit LabelDirectory(const fs::path& path) : path_(path) {
    if (!path.is_absolute() || path.native().find(fs::path::value_type{}) != path.native().npos)
      LabelFailure("Profile label directory must be an absolute path without NUL characters.");
#if _WIN32
    handle_ = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (handle_ == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(handle_, FileAttributeTagInfo, &info, sizeof(info))
        || !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
      if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
      LabelFailure("Profile label directory must be an ordinary directory, not a link or reparse point.");
    }
#else
    handle_ = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (handle_ < 0) LabelFailure("Profile label directory must be an accessible ordinary directory, not a link.");
#endif
  }
  ~LabelDirectory() {
#if _WIN32
    CloseHandle(handle_);
#else
    close(handle_);
#endif
  }
  LabelDirectory(const LabelDirectory&) = delete;
  LabelDirectory& operator=(const LabelDirectory&) = delete;

  std::optional<std::string> Read(const fs::path& name, std::optional<std::string_view> remove = std::nullopt) const {
#if _WIN32
    const auto file = CreateFileW((path_ / name).c_str(), GENERIC_READ | (remove ? DELETE : 0), FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::nullopt;
      LabelFailure("Could not safely open the profile label file.");
    }
    struct Close { HANDLE value; ~Close() { CloseHandle(value); } } close{file};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info)
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        || info.nNumberOfLinks != 1 || info.nFileSizeHigh || info.nFileSizeLow > kLabelLimit)
      LabelFailure("Profile label must be a small ordinary file without links or reparse points.");
    std::string bytes(info.nFileSizeLow, '\0');
    DWORD count = 0;
    if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) || count != bytes.size())
      LabelFailure("Could not read the profile label file.");
    if (remove) {
      if (bytes != *remove) LabelFailure("Previous profile label was changed; it was left untouched.");
      FILE_DISPOSITION_INFO disposition{TRUE};
      if (!SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition)))
        LabelFailure("Could not remove the previous profile label; the new label was kept.");
    }
#else
    const auto file = openat(handle_, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (file < 0) {
      if (errno == ENOENT) return std::nullopt;
      LabelFailure("Could not safely open the profile label file.");
    }
    struct Close { int value; ~Close() { close(value); } } closer{file};
    struct stat info{};
    if (fstat(file, &info) != 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1
        || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > kLabelLimit)
      LabelFailure("Profile label must be a small ordinary file without links.");
    std::string bytes(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      const auto count = read(file, bytes.data() + offset, bytes.size() - offset);
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) LabelFailure("Could not read the profile label file.");
      offset += static_cast<std::size_t>(count);
    }
    if (remove) {
      if (bytes != *remove) LabelFailure("Previous profile label was changed; it was left untouched.");
      struct stat current{};
      if (fstatat(handle_, name.c_str(), &current, AT_SYMLINK_NOFOLLOW) != 0
          || current.st_dev != info.st_dev || current.st_ino != info.st_ino || current.st_nlink != 1
          || unlinkat(handle_, name.c_str(), 0) != 0)
        LabelFailure("Could not remove the previous profile label; the new label was kept.");
    }
#endif
    return bytes;
  }

  bool Create(const fs::path& name, std::string_view bytes) const {
#if _WIN32
    const auto file = CreateFileW((path_ / name).c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      if (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS) return false;
      LabelFailure("Could not create the profile label file.");
    }
    DWORD count = 0;
    const bool written = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr)
        && count == bytes.size() && FlushFileBuffers(file);
    if (!written) {
      FILE_DISPOSITION_INFO disposition{TRUE};
      const bool removed = SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
      CloseHandle(file);
      LabelFailure(removed ? "Could not write the profile label; the incomplete file was removed."
                           : "Could not write the profile label; its incomplete file needs inspection.");
    }
    CloseHandle(file);
#else
    const auto file = openat(handle_, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (file < 0) {
      if (errno == EEXIST) return false;
      LabelFailure("Could not create the profile label file.");
    }
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      const auto count = write(file, bytes.data() + offset, bytes.size() - offset);
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) break;
      offset += static_cast<std::size_t>(count);
    }
    const bool written = offset == bytes.size() && fsync(file) == 0;
    struct stat created{}, current{};
    const bool same = fstat(file, &created) == 0
        && fstatat(handle_, name.c_str(), &current, AT_SYMLINK_NOFOLLOW) == 0
        && created.st_dev == current.st_dev && created.st_ino == current.st_ino && current.st_nlink == 1;
    const bool removed = !written && same && unlinkat(handle_, name.c_str(), 0) == 0;
    close(file);
    if (!written) LabelFailure(removed ? "Could not write the profile label; the incomplete file was removed."
                                      : "Could not write the profile label; its incomplete file needs inspection.");
#endif
    return true;
  }

  void Remove(const fs::path& name, std::string_view expected) const { (void)Read(name, expected); }
private:
  fs::path path_;
#if _WIN32
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int handle_ = -1;
#endif
};
} // namespace

fs::path ProfileLabelFilename(std::string_view display_name)
{
  return fs::u8path("Profile - " + SafeName(display_name) + ".txt");
}

ProfileLabelResult UpdateProfileLabel(const fs::path& directory, std::string_view profile_id,
                                     std::string_view display_name, std::string_view previous_name)
{
  ProfileLabelResult result;
  try {
    if (!ValidId(profile_id)) LabelFailure("Profile label requires the immutable profile ID.");
    const auto filename = ProfileLabelFilename(display_name);
    const auto bytes = LabelBytes(profile_id, display_name);
    LabelDirectory storage(directory);
    result.changed = storage.Create(filename, bytes);
    if (!result.changed && storage.Read(filename) != bytes)
      LabelFailure("The profile label filename is occupied by different contents; that file was left untouched.");
    if (!previous_name.empty()) {
      const auto previous = ProfileLabelFilename(previous_name);
      if (previous != filename) storage.Remove(previous, LabelBytes(profile_id, previous_name));
    }
  } catch (const std::exception& error) { result.warning = error.what(); }
  return result;
}
} // namespace stfc::profiles
