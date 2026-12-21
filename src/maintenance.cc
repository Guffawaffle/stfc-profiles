#include "stfc_profiles/maintenance.h"
#include "stfc_profiles/catalog.h"
#include "stfc_profiles/identity.h"
#include "maintenance_plan.h"
#include "process_activity.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>
#include <thread>
#if _WIN32
#include <Windows.h>
#include "maintenance_close.h"
#include <TlHelp32.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <sddl.h>
#include <winternl.h>
#include <wincrypt.h>
#endif

namespace stfc::profiles {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
constexpr std::size_t SessionLimit = 256, PlanLimit = MaintenanceSnapshotByteLimit;
constexpr std::size_t ArgumentLimit = 8;
[[noreturn]] void Fail(const char* code, std::string message) { throw CatalogError(code, std::move(message)); }
std::string Utf8(const fs::path& path) {
  const auto s = path.u8string();
  return {s.begin(), s.end()};
}
fs::path Path(std::string_view s) {
  if (s.size() > 32768 || s.find('\0') != s.npos)
    Fail("invalid_maintenance_plan", "Invalid maintenance path.");
  return fs::u8path(s);
}
bool LauncherLocale(std::string_view value) {
  if (value.empty() || value.size() > 63)
    return false;
  const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
  const auto alphanumeric = [&](char c) { return letter(c) || (c >= '0' && c <= '9'); };
  bool first = true, needs_operand = false, private_use = false;
  std::set<char> extensions;
  for (std::size_t offset = 0; offset < value.size();) {
    const auto end = value.find('-', offset);
    const auto part = value.substr(offset, end == value.npos ? value.size() - offset : end - offset);
    if (part.empty() || part.size() > 8 || !std::ranges::all_of(part, alphanumeric))
      return false;
    if (first) {
      if (part.size() < 2 || !std::ranges::all_of(part, letter))
        return false;
      first = false;
    } else if (private_use)
      needs_operand = false;
    else if (part.size() == 1) {
      if (needs_operand)
        return false;
      const auto key = part[0] >= 'A' && part[0] <= 'Z' ? static_cast<char>(part[0] - 'A' + 'a') : part[0];
      if (!extensions.insert(key).second)
        return false;
      private_use = key == 'x';
      needs_operand = true;
    } else
      needs_operand = false;
    if (end == value.npos)
      break;
    offset = end + 1;
    if (offset == value.size())
      return false;
  }
  return !needs_operand;
}
void Args(const std::vector<std::string>& args, std::string_view id) {
  if (args.size() > ArgumentLimit || args.size() % 2)
    Fail("maintenance_route_unknown", "The game uses unsupported launch arguments.");
  std::set<std::string> flags;
  std::string selected;
  for (std::size_t i = 0; i < args.size(); i += 2) {
    const auto& flag = args[i];
    const auto& value = args[i + 1];
    const bool official = id.empty() && (flag == "--tracking_payload" || flag == "--xsolla-locale");
    if ((flag != "-stfc-profile" && flag != "-ccm" && flag != "-logFile" && !official) || !flags.insert(flag).second ||
        value.empty() || value.size() > 4096 || value.find_first_of("\0\r\n", 0, 3) != value.npos)
      Fail("maintenance_route_unknown", "The game uses unsupported launch arguments.");
    if (flag == "--xsolla-locale" && !LauncherLocale(value))
      Fail("maintenance_route_unknown", "The game uses unsupported launch arguments.");
    if (flag == "-stfc-profile") {
      if (!ValidId(value))
        Fail("maintenance_route_unknown", "The profile launch ID is invalid.");
      selected = value;
    }
  }
  if (selected != id)
    Fail("maintenance_route_unknown", "The launch route does not match the admitted profile.");
}
#if _WIN32
struct Handle {
  HANDLE value = INVALID_HANDLE_VALUE;
  Handle() = default;
  explicit Handle(HANDLE v) : value(v) {}
  ~Handle() {
    if (value && value != INVALID_HANDLE_VALUE)
      CloseHandle(value);
  }
  Handle(Handle&& h) noexcept : value(h.value) { h.value = INVALID_HANDLE_VALUE; }
  Handle& operator=(Handle&& h) noexcept {
    if (this != &h) {
      if (value && value != INVALID_HANDLE_VALUE)
        CloseHandle(value);
      value = h.value;
      h.value = INVALID_HANDLE_VALUE;
    }
    return *this;
  }
  explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
};
std::uint64_t Started(HANDLE h) {
  FILETIME a{}, b{}, c{}, d{};
  if (!GetProcessTimes(h, &a, &b, &c, &d))
    Fail("process_unobservable", "Could not inspect a game process creation time.");
  return (static_cast<std::uint64_t>(a.dwHighDateTime) << 32) | a.dwLowDateTime;
}
fs::path Image(HANDLE h) {
  std::wstring s(32768, L'\0');
  DWORD count = static_cast<DWORD>(s.size());
  if (!QueryFullProcessImageNameW(h, 0, s.data(), &count))
    Fail("process_unobservable", "Could not inspect a game executable.");
  s.resize(count);
  return fs::canonical(s);
}
bool SamePath(const fs::path& a, const fs::path& b) {
  return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}
std::wstring Quote(std::wstring_view s) {
  std::wstring out = L"\"";
  std::size_t slashes = 0;
  for (wchar_t ch : s) {
    if (ch == L'\\') {
      ++slashes;
      continue;
    }
    out.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
    slashes = 0;
    out += ch;
  }
  out.append(slashes * 2, L'\\');
  out += L'"';
  return out;
}
std::string Token() {
  std::array<unsigned char, 32> bytes{};
  if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
    Fail("random_failed", "Could not reserve installation maintenance.");
  constexpr char hex[] = "0123456789abcdef";
  std::string s;
  for (auto b : bytes) {
    s += hex[b >> 4];
    s += hex[b & 15];
  }
  return s;
}
bool TokenShape(std::string_view s) { return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == s.npos; }
std::wstring AdmissionEvent(std::string_view authorization, DWORD pid) {
  return L"Local\\STFCProfilesMaintenanceAdmission-" + std::wstring(authorization.begin(), authorization.end()) + L"-" +
         std::to_wstring(pid);
}
fs::path RetainedPath(HANDLE file) {
  std::wstring resolved(32768, L'\0');
  const auto n = GetFinalPathNameByHandleW(file, resolved.data(), static_cast<DWORD>(resolved.size()),
                                           FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (!n || n >= resolved.size())
    Fail("invalid_path", "Could not retain the maintenance file path.");
  resolved.resize(n);
  if (resolved.starts_with(L"\\\\?\\UNC\\"))
    resolved = L"\\\\" + resolved.substr(8);
  else if (resolved.starts_with(L"\\\\?\\"))
    resolved.erase(0, 4);
  return resolved;
}
struct Gate {
  Handle file;
  bool locked = false;
  std::string identity;
  fs::path path;
  explicit Gate(const fs::path& game) {
    const auto root = detail::InitializeMaintenanceCatalog();
    InstallationLease observation(root, game, false, true);
    identity = observation.PhysicalIdentity();
    path = root / ".locks" / ("maintenance-" + observation.Key() + ".lock");
    file = Handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    FILE_ATTRIBUTE_TAG_INFO attr{};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || !GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &attr, sizeof(attr)) ||
        !GetFileInformationByHandle(file.value, &info) ||
        attr.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY) || info.nNumberOfLinks != 1)
      Fail("invalid_path", "Maintenance coordination requires an ordinary singly linked lifecycle file.");
    if (!SamePath(RetainedPath(file.value), path))
      Fail("root_redirected", "The maintenance lifecycle path was redirected.");
  }
  ~Gate() {
    if (locked) {
      OVERLAPPED o{};
      UnlockFileEx(file.value, 0, 1, 0, &o);
    }
  }
  bool Lock(bool exclusive) {
    OVERLAPPED o{};
    if (LockFileEx(file.value, LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0), 0, 1, 0, &o)) {
      locked = true;
      return true;
    }
    if (GetLastError() != ERROR_LOCK_VIOLATION && GetLastError() != ERROR_IO_PENDING)
      Fail("lock_failed", "Could not acquire installation maintenance access.");
    return false;
  }
  Json Read() {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 || size.QuadPart > 4096)
      Fail("maintenance_busy", "The maintenance reservation needs inspection.");
    LARGE_INTEGER offset{};
    offset.QuadPart = 1;
    if (!SetFilePointerEx(file.value, offset, nullptr, FILE_BEGIN))
      Fail("maintenance_busy", "Could not read maintenance reservation.");
    std::string text(static_cast<std::size_t>(size.QuadPart) - 1, '\0');
    DWORD read = 0;
    if (!ReadFile(file.value, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) || read != text.size())
      Fail("maintenance_busy", "Could not read maintenance reservation.");
    try {
      return Json::parse(text);
    } catch (...) {
      Fail("maintenance_busy", "The maintenance reservation needs inspection.");
    }
  }
  void Write(std::string_view token) {
    Json j{{"schema", 1},
           {"token", token},
           {"processId", GetCurrentProcessId()},
           {"started", Started(GetCurrentProcess())},
           {"physicalIdentity", identity}};
    auto text = j.dump();
    LARGE_INTEGER p{};
    p.QuadPart = 1;
    DWORD written = 0;
    if (!SetFilePointerEx(file.value, p, nullptr, FILE_BEGIN) ||
        !WriteFile(file.value, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) ||
        written != text.size() || !SetEndOfFile(file.value) || !FlushFileBuffers(file.value))
      Fail("write_failed", "Could not publish the maintenance reservation.");
  }
  void Authorize(std::string_view token) {
    if (!TokenShape(token))
      Fail("maintenance_busy", "Another operation owns this installation.");
    Handle probe(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!probe)
      Fail("maintenance_owner_exited", "The maintenance reservation is unavailable.");
    OVERLAPPED overlap{};
    if (LockFileEx(probe.value, LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &overlap)) {
      UnlockFileEx(probe.value, 0, 1, 0, &overlap);
      Fail("maintenance_owner_exited", "The maintenance reservation has been released.");
    }
    if (GetLastError() != ERROR_LOCK_VIOLATION && GetLastError() != ERROR_IO_PENDING)
      Fail("maintenance_owner_exited", "The maintenance reservation cannot be verified.");
    const auto j = Read();
    if (j.value("schema", 0) != 1 || j.value("token", std::string{}) != token ||
        j.value("physicalIdentity", std::string{}) != identity)
      Fail("maintenance_busy", "The maintenance authorization does not match this installation.");
    const auto pid = j.at("processId").get<std::uint32_t>();
    Handle owner(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    if (!owner || WaitForSingleObject(owner.value, 0) != WAIT_TIMEOUT ||
        Started(owner.value) != j.at("started").get<std::uint64_t>())
      Fail("maintenance_owner_exited", "The maintenance owner is no longer running.");
  }
};
std::wstring RemoteText(HANDLE process, const UNICODE_STRING& text) {
  if (text.Length % 2 || text.Length > 32766 || text.Length > text.MaximumLength || (text.Length && !text.Buffer))
    Fail("maintenance_route_unknown", "The game's launch route could not be reconstructed.");
  std::wstring value(text.Length / 2, L'\0');
  SIZE_T read = 0;
  if (text.Length &&
      (!ReadProcessMemory(process, text.Buffer, value.data(), text.Length, &read) || read != text.Length))
    Fail("maintenance_route_unknown", "The game's launch route could not be reconstructed.");
  if (value.find(L'\0') != value.npos)
    Fail("maintenance_route_unknown", "The game's launch route is invalid.");
  return value;
}
void Route(HANDLE process, MaintenanceSession& row, bool restart_route = true) {
#if defined(_WIN64)
  using Query = NTSTATUS(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
  const auto query =
      reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
  PROCESS_BASIC_INFORMATION basic{};
  ULONG size = 0;
  BOOL wow = FALSE;
  if (!query || !IsWow64Process(process, &wow) || wow ||
      query(process, ProcessBasicInformation, &basic, sizeof(basic), &size) < 0)
    Fail("maintenance_route_unknown", "The game's launch route could not be reconstructed.");
  void* parameters = nullptr;
  SIZE_T read = 0;
  if (!ReadProcessMemory(process, reinterpret_cast<const char*>(basic.PebBaseAddress) + 0x20, &parameters,
                         sizeof(parameters), &read) ||
      read != sizeof(parameters) || !parameters)
    Fail("maintenance_route_unknown", "The game's launch route could not be reconstructed.");
  UNICODE_STRING cwd{}, command{};
  if (!ReadProcessMemory(process, reinterpret_cast<const char*>(parameters) + 0x38, &cwd, sizeof(cwd), &read) ||
      read != sizeof(cwd) ||
      !ReadProcessMemory(process, reinterpret_cast<const char*>(parameters) + 0x70, &command, sizeof(command), &read) ||
      read != sizeof(command))
    Fail("maintenance_route_unknown", "The game's launch route could not be reconstructed.");
  const auto line = RemoteText(process, command);
  if (restart_route)
    row.working_directory = fs::canonical(RemoteText(process, cwd));
  int argc = 0;
  auto argv = CommandLineToArgvW(line.c_str(), &argc);
  if (!argv || argc < 1) {
    if (argv)
      LocalFree(argv);
    Fail("maintenance_route_unknown", "The game's launch route is invalid.");
  }
  try {
    if (argc > (restart_route ? ArgumentLimit + 1 : 257))
      Fail("maintenance_route_unknown", "The game uses unsupported launch arguments.");
    if (restart_route && !SamePath(fs::canonical(argv[0]), row.executable))
      Fail("maintenance_route_unknown", "The game's executable route is ambiguous.");
    for (int i = 1; i < argc; ++i)
      row.arguments.push_back(Utf8(fs::path(argv[i])));
  } catch (...) {
    LocalFree(argv);
    throw;
  }
  LocalFree(argv);
  row.profile_id = detail::ActivityProfile(row.arguments);
  if (restart_route)
    Args(row.arguments, row.profile_id);
#else
  Fail("unsupported_platform", "Session maintenance requires a native Windows x64 host.");
#endif
}
bool CurrentUserProcess(HANDLE process) {
  const auto user = [](HANDLE owner) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(owner, TOKEN_QUERY, &raw))
      Fail("process_unobservable", "A game process owner could not be inspected.");
    Handle token(raw);
    DWORD size = 0;
    (void)GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
    if (size < sizeof(TOKEN_USER) || size > 65536)
      Fail("process_unobservable", "A game process owner could not be inspected.");
    std::vector<unsigned char> data(size);
    if (!GetTokenInformation(token.value, TokenUser, data.data(), size, &size))
      Fail("process_unobservable", "A game process owner could not be inspected.");
    LPSTR sid = nullptr;
    if (!ConvertSidToStringSidA(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid))
      Fail("process_unobservable", "A game process owner could not be inspected.");
    std::string result(sid);
    LocalFree(sid);
    return result;
  };
  return user(process) == user(GetCurrentProcess());
}
std::vector<MaintenanceSession> Inventory(const fs::path& root, const fs::path& game, const std::string& physical,
                                        bool activity_only = false) {
  std::vector<MaintenanceSession> rows;
  Json catalog, sessions;
  if (!activity_only) {
    catalog =
      Json::parse(ExecuteCatalogRequest(Json{{"apiVersion", 2}, {"operation", "list"}, {"root", Utf8(root)}}.dump()));
    sessions = Json::parse(
      ExecuteCatalogRequest(Json{{"apiVersion", 2}, {"operation", "sessions"}, {"root", Utf8(root)}}.dump()));
    if (!catalog.value("ok", false) || !sessions.value("ok", false))
      Fail("maintenance_inventory_failed", "The profile catalog could not be inspected.");
  }
  Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  PROCESSENTRY32W entry{sizeof(entry)};
  if (!snapshot || !Process32FirstW(snapshot.value, &entry))
    Fail("process_unobservable", "Could not enumerate game sessions.");
  do {
    if (CompareStringOrdinal(entry.szExeFile, -1, L"prime.exe", -1, TRUE) != CSTR_EQUAL)
      continue;
    constexpr DWORD identity_access = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    constexpr DWORD route_access = identity_access | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ;
    Handle process(OpenProcess(activity_only ? identity_access : route_access, FALSE, entry.th32ProcessID));
    if (!process) {
      if (GetLastError() == ERROR_INVALID_PARAMETER)
        continue;
      Fail("process_unobservable", "A game process cannot be inspected. Close it before maintenance.");
    }
    if (WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0)
      continue;
    const auto image = Image(process.value);
    InstallationLease observed(root, image.parent_path(), false, true);
    if (observed.PhysicalIdentity() != physical)
      continue;
    if (activity_only && !CurrentUserProcess(process.value))
      continue;
    if (rows.size() >= SessionLimit)
      Fail("size_limit", "Too many game sessions for one maintenance operation.");
    MaintenanceSession row;
    row.process_id = entry.th32ProcessID;
    row.started = Started(process.value);
    row.executable = image;
    row.label = "Ordinary login";
    try {
      Handle route;
      if (activity_only) {
        route = Handle(OpenProcess(route_access, FALSE, row.process_id));
        if (!route || Started(route.value) != row.started || WaitForSingleObject(route.value, 0) != WAIT_TIMEOUT)
          Fail("process_unobservable", "The game process changed before reading its launch arguments.");
      }
      Route(activity_only ? route.value : process.value, row, !activity_only);
      if (!SamePath(row.executable, game / "prime.exe"))
        Fail("maintenance_route_unknown", "The physical installation has a different launch spelling.");
      if (!activity_only && !row.profile_id.empty()) {
        bool admitted = false;
        for (const auto& s : sessions.at("sessions"))
          if (s.value("id", std::string{}) == row.profile_id && s.value("processId", 0u) == row.process_id &&
              s.value("started", std::string{}) == std::to_string(row.started) &&
              s.value("phase", std::string{}) == "ready")
            admitted = true;
        if (!admitted)
          Fail("maintenance_route_unknown", "The named session has not confirmed its profile admission.");
        bool named = false;
        for (const auto& p : catalog.at("profiles"))
          if (p.at("id") == row.profile_id) {
            row.label = p.at("name").get<std::string>();
            named = true;
            break;
          }
        if (!named)
          Fail("maintenance_route_unknown", "The named session's catalog entry is unavailable.");
      }
    } catch (const std::exception&) {
      row.phase = "needs-attention";
      row.message = "This session's launch route could not be verified. Close it manually before maintenance.";
      row.arguments.clear();
      row.working_directory.clear();
    }
    if (WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0)
      continue;
    rows.push_back(std::move(row));
  } while (Process32NextW(snapshot.value, &entry));
  if (GetLastError() != ERROR_NO_MORE_FILES)
    Fail("process_unobservable", "The game-session snapshot was incomplete.");
  std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.process_id < b.process_id; });
  return rows;
}
Handle Captured(const MaintenanceSession& row) {
  Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, row.process_id));
  if (!process) {
    if (GetLastError() == ERROR_INVALID_PARAMETER)
      return {};
    Fail("process_unobservable", "A captured game process could not be inspected.");
  }
  if (WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0)
    return {};
  if (Started(process.value) != row.started || !SamePath(Image(process.value), row.executable))
    Fail("session_changed", "A captured game identity changed; it will not be closed.");
  return process;
}
// Atomic job admission prevents an owner crash from leaving a suspended child
// that looks live to recovery but can never finish startup.
struct StartupJob {
  Handle job;
  STARTUPINFOEXW startup{};
  std::vector<BYTE> attributes;
  StartupJob() : job(CreateJobObjectW(nullptr,nullptr)) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))
      Fail("launch_failed","Could not protect ordinary startup from an interrupted controller.");
    SIZE_T bytes=0;
    InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
    if (!bytes) Fail("launch_failed","Windows startup-job attributes are unavailable.");
    attributes.resize(bytes);
    auto list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(list,1,0,&bytes))
      Fail("launch_failed","Could not initialize ordinary startup-job attributes.");
    startup.lpAttributeList=list;
    startup.StartupInfo.cb=sizeof(startup);
    if (!UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,&job.value,sizeof(job.value),nullptr,nullptr)) {
      DeleteProcThreadAttributeList(list); startup.lpAttributeList=nullptr;
      Fail("launch_failed","Windows could not bind the ordinary startup job.");
    }
  }
  ~StartupJob() { if (startup.lpAttributeList) DeleteProcThreadAttributeList(startup.lpAttributeList); }
  void Admit() {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    if (!SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)))
      Fail("launch_failed","Could not complete ordinary startup-job admission.");
  }
};
BOOL CALLBACK CloseWindow(HWND window, LPARAM raw) noexcept {
  auto& request = *reinterpret_cast<detail::CloseRequest*>(raw);
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  if (pid == request.pid)
    request.Observe(IsWindowVisible(window) != FALSE, GetWindow(window, GW_OWNER) != nullptr,
                    [window] { return PostMessageW(window, WM_CLOSE, 0, 0); });
  return TRUE;
}

// A detached maintenance worker has no game logger. Keep only structural facts about the
// confirmed PID. Never serialize a session, a window title, a command line or a recovery token.
void LogClose(const fs::path& root, DWORD pid, const char* event, const detail::CloseRequest* request = nullptr,
              bool first = false, DWORD error = 0) noexcept {
  try {
    using namespace std::chrono;
    const auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    Json record{{"utcMs", now}, {"pid", pid}, {"event", event}};
    if (request)
      record.update(request->Details());
    if (error)
      record["error"] = error;
    const auto line = record.dump() + '\n';
    const auto path = root / "session-close.log";
    Handle file(CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
                            OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || GetFileType(file.value) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.value, &info) ||
        info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY) || info.nNumberOfLinks != 1)
      return;
    if (!SamePath(RetainedPath(file.value), path))
      return;
    LARGE_INTEGER end{};
    if (!SetFilePointerEx(file.value, {}, &end, FILE_END))
      return;
    // Roll only at the start of a new group so a timeout cannot lose its request.
    if (first && end.QuadPart >= 1024 * 1024 &&
        (!SetFilePointerEx(file.value, {}, nullptr, FILE_BEGIN) || !SetEndOfFile(file.value)))
      return;
    DWORD written = 0;
    WriteFile(file.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
  } catch (...) {
    // Diagnostics must never block a normal close or change the maintenance outcome.
  }
}
#endif
MaintenancePlan Decode(std::string_view text) {
  if (text.size() > PlanLimit)
    Fail("size_limit", "The restart plan is too large.");
  Json j;
  try {
    std::vector<std::set<std::string>> keys;
    j = Json::parse(text, [&](int, Json::parse_event_t event, Json& value) {
      if (event == Json::parse_event_t::object_start)
        keys.emplace_back();
      else if (event == Json::parse_event_t::key && !keys.back().insert(value.get<std::string>()).second)
        Fail("invalid_maintenance_plan", "The restart plan contains duplicate keys.");
      else if (event == Json::parse_event_t::object_end)
        keys.pop_back();
      return true;
    });
  } catch (...) {
    Fail("invalid_maintenance_plan", "The restart plan is invalid.");
  }
  if (j.value("schema", std::string{}) != "stfc-profiles-maintenance/v1" || !j.at("sessions").is_array() ||
      j.at("sessions").size() > SessionLimit)
    Fail("invalid_maintenance_plan", "The restart plan is unsupported.");
  MaintenancePlan p;
  p.game_directory = Path(j.at("gameDirectory").get<std::string>());
  p.physical_identity = j.at("physicalIdentity").get<std::string>();
  p.phase = j.at("phase").get<std::string>();
  p.message = j.at("message").get<std::string>();
  p.recovery_id = j.value("recoveryId", std::string{});
#if _WIN32
  if (!p.recovery_id.empty() && !TokenShape(p.recovery_id))
    Fail("invalid_maintenance_plan", "The recovery intent identifier is invalid.");
#endif
  if (!p.game_directory.is_absolute() || p.message.size() > 4096 ||
      (p.phase != "preview" && p.phase != "reserved" && p.phase != "closing" && p.phase != "stopped" &&
       p.phase != "cancelled" && p.phase != "close-failed" && p.phase != "applying" && p.phase != "applied" &&
       p.phase != "restarting" && p.phase != "restart-failed" && p.phase != "complete"))
    Fail("invalid_maintenance_plan", "The restart plan has an invalid phase or installation.");
  std::set<std::uint32_t> pids;
  std::set<std::string> ids;
  for (const auto& a : j.at("sessions")) {
    if (!a.at("processId").is_number_unsigned() || a.at("processId").get<std::uint64_t>() > UINT32_MAX ||
        !a.at("started").is_number_unsigned() ||
        (a.contains("restartedProcessId") && (!a.at("restartedProcessId").is_number_unsigned() ||
                                              a.at("restartedProcessId").get<std::uint64_t>() > UINT32_MAX)) ||
        (a.contains("restartedStarted") && !a.at("restartedStarted").is_number_unsigned()))
      Fail("invalid_maintenance_plan", "The restart plan contains invalid process identity numbers.");
    MaintenanceSession s;
    s.process_id = a.at("processId").get<std::uint32_t>();
    s.started = a.at("started").get<std::uint64_t>();
    s.executable = Path(a.at("executable").get<std::string>());
    s.working_directory = Path(a.at("workingDirectory").get<std::string>());
    s.profile_id = a.at("profileId").get<std::string>();
    s.label = a.at("label").get<std::string>();
    s.arguments = a.at("arguments").get<std::vector<std::string>>();
    s.phase = a.at("phase").get<std::string>();
    s.message = a.at("message").get<std::string>();
    s.reopen = a.at("reopen").get<bool>();
    s.restarted_process_id = a.value("restartedProcessId", 0u);
    s.restarted_started = a.value("restartedStarted", std::uint64_t{});
    s.working_directory_identity = a.value("workingDirectoryIdentity", std::string{});
    if (s.working_directory_identity.size() > 256)
      Fail("invalid_maintenance_plan", "The working directory identity is invalid.");
#if _WIN32
    const bool expected_executable = SamePath(s.executable.lexically_normal(), p.game_directory / "prime.exe");
#else
    const bool expected_executable = s.executable.lexically_normal() == p.game_directory / "prime.exe";
#endif
    if (!s.process_id || !s.started || !pids.insert(s.process_id).second ||
        (!s.profile_id.empty() && (!ValidId(s.profile_id) || !ids.insert(s.profile_id).second)) ||
        s.label.size() > 512 || s.message.size() > 4096 || !s.executable.is_absolute() ||
        !s.working_directory.is_absolute() || !expected_executable ||
        (s.phase != "running" && s.phase != "stopped" && s.phase != "started" && s.phase != "ready" &&
         s.phase != "restart-failed" && s.phase != "close-failed" && s.phase != "needs-attention" &&
         s.phase != "closing" && s.phase != "restarting"))
      Fail("invalid_maintenance_plan", "The restart plan contains an invalid session.");
    Args(s.arguments, s.profile_id);
    p.sessions.push_back(std::move(s));
  }
  return p;
}
#if _WIN32
constexpr std::size_t RecoveryFileLimit = MaintenanceSnapshotByteLimit + 32768;
std::string RecoveryPrefix(const InstallationLease& observation) {
  return "reopen-" + observation.Key() + "-";
}
fs::path RecoveryFile(const fs::path& root, const InstallationLease& observation, std::string_view id) {
  if (!TokenShape(id)) Fail("invalid_recovery_intent", "The recovery intent identifier is invalid.");
  return root / ".locks" / (RecoveryPrefix(observation) + std::string(id) + ".bin");
}
Handle RecoveryHandle(const fs::path& file, bool missing_ok = false) {
  Handle handle(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!handle) {
    if (missing_ok && GetLastError() == ERROR_FILE_NOT_FOUND) return {};
    Fail("invalid_recovery_intent", "The retained restart intent is unavailable.");
  }
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(handle.value, &info)
      || info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)
      || info.nNumberOfLinks != 1)
    Fail("invalid_recovery_intent", "The retained restart intent must be an ordinary singly linked file.");
  return handle;
}
struct RecoveryBlob {
  DATA_BLOB value{};
  ~RecoveryBlob() { if (value.pbData) { SecureZeroMemory(value.pbData,value.cbData); LocalFree(value.pbData); } }
};
std::string RecoveryEntropy(const InstallationLease& observation) {
  return "stfc-profiles-reopen-v1:" + observation.PhysicalIdentity();
}
Json ReadRecovery(const fs::path& file, const InstallationLease& observation) {
  auto handle = RecoveryHandle(file);
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(handle.value, &size) || size.QuadPart <= 0 || size.QuadPart > RecoveryFileLimit)
    Fail("invalid_recovery_intent", "The retained restart intent exceeds its supported size.");
  std::vector<BYTE> encrypted(static_cast<std::size_t>(size.QuadPart));
  DWORD count = 0;
  if (!ReadFile(handle.value, encrypted.data(), static_cast<DWORD>(encrypted.size()), &count, nullptr)
      || count != encrypted.size())
    Fail("invalid_recovery_intent", "The retained restart intent could not be read.");
  auto salt = RecoveryEntropy(observation);
  DATA_BLOB input{static_cast<DWORD>(encrypted.size()),encrypted.data()};
  DATA_BLOB entropy{static_cast<DWORD>(salt.size()),reinterpret_cast<BYTE*>(salt.data())};
  RecoveryBlob plain;
  if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain.value)
      || plain.value.cbData > RecoveryFileLimit)
    Fail("invalid_recovery_intent", "The retained restart intent could not be authenticated for this installation and user.");
  try { return Json::parse(plain.value.pbData, plain.value.pbData + plain.value.cbData); }
  catch (...) { Fail("invalid_recovery_intent", "The retained restart intent is malformed."); }
}
void SaveRecovery(const fs::path& root, const InstallationLease& observation, const MaintenancePlan& plan) {
  if (plan.recovery_id.empty()) return;
  const auto file = RecoveryFile(root, observation, plan.recovery_id);
  { auto existing = RecoveryHandle(file, true); }
  const bool resolved = (plan.phase == "complete" || plan.phase == "applied")
      && std::ranges::all_of(plan.sessions, [](const auto& row) {
        return !row.reopen || row.phase == "started" || row.phase == "ready";
      });
  Json record{{"schema","stfc-profiles-reopen/v1"},{"recoveryId",plan.recovery_id},
              {"physicalIdentity",observation.PhysicalIdentity()},
              {"resolved",resolved},{"plan",detail::EncodeMaintenancePlan(plan)}};
  auto text = record.dump();
  struct Wipe { std::string& text; ~Wipe(){ if (!text.empty()) SecureZeroMemory(text.data(),text.size()); } } wipe{text};
  if (text.size() > RecoveryFileLimit - 8192) Fail("size_limit", "The retained restart intent is too large.");
  auto salt = RecoveryEntropy(observation);
  DATA_BLOB input{static_cast<DWORD>(text.size()),reinterpret_cast<BYTE*>(text.data())};
  DATA_BLOB entropy{static_cast<DWORD>(salt.size()),reinterpret_cast<BYTE*>(salt.data())};
  RecoveryBlob protected_bytes;
  if (!CryptProtectData(&input,L"STFC Profiles restart intent",&entropy,nullptr,nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN,&protected_bytes.value)
      || protected_bytes.value.cbData > RecoveryFileLimit)
    Fail("write_failed", "Could not protect the restart intent before changing sessions.");
  const auto staged = file.parent_path() / (".reopen-writing-" + Token());
  Handle output(CreateFileW(staged.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
  DWORD written=0;
  if (!output || !WriteFile(output.value,protected_bytes.value.pbData,protected_bytes.value.cbData,&written,nullptr)
      || written != protected_bytes.value.cbData || !FlushFileBuffers(output.value))
    Fail("write_failed", "Could not retain restart intent before changing sessions.");
  output = {};
  if (!MoveFileExW(staged.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
    Fail("write_failed", "Could not publish the retained restart intent. Existing evidence was preserved.");
  if (resolved) {
    const auto done = file.parent_path() / ("reopen-complete-" + observation.Key() + "-" + plan.recovery_id + ".bin");
    if (!MoveFileExW(file.c_str(),done.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
      Fail("write_failed", "Sessions completed, but their retained intent could not be archived.");
  }
}
MaintenancePlan RecoveryPlan(const Json& record, const InstallationLease& observation, std::string_view id) {
  if (record.value("schema",std::string{}) != "stfc-profiles-reopen/v1"
      || record.value("recoveryId",std::string{}) != id
      || record.value("physicalIdentity",std::string{}) != observation.PhysicalIdentity()
      || !record.contains("resolved") || !record.at("resolved").is_boolean())
    Fail("invalid_recovery_intent", "The retained restart intent does not match this installation.");
  auto plan = Decode(record.at("plan").dump());
  if (!SamePath(plan.game_directory,observation.Directory()) || plan.physical_identity != observation.PhysicalIdentity()
      || plan.recovery_id != id || plan.sessions.empty())
    Fail("invalid_recovery_intent", "The retained restart group is invalid.");
  detail::CheckMaintenanceIntentCapacity(plan);
  for (const auto& row:plan.sessions)
    if (row.working_directory_identity.empty())
      Fail("invalid_recovery_intent", "The retained working directory identity is missing.");
  return plan;
}
void RefreshRecoveryRows(MaintenancePlan& plan, const std::vector<MaintenanceSession>& current) {
  if (std::ranges::any_of(current,[](const auto& live){return live.phase=="needs-attention";}))
    Fail("maintenance_route_unknown", "A live session needs inspection before interrupted sessions can reopen.");
  std::vector<bool> used(current.size());
  for (auto& row:plan.sessions) {
    row.phase="stopped"; row.message.clear(); row.reopen=true;
    row.restarted_process_id=0; row.restarted_started=0;
    for (std::size_t i=0;i<current.size();++i) {
      const auto& live=current[i];
      const bool route = !row.profile_id.empty() ? row.profile_id==live.profile_id
        : live.profile_id.empty() && row.arguments==live.arguments && SamePath(row.working_directory,live.working_directory);
      if (used[i] || !route) continue;
      used[i]=true; row.phase="ready"; row.reopen=false;
      row.restarted_process_id=live.process_id; row.restarted_started=live.started;
      row.message="Already running; this session will stay open.";
      break;
    }
  }
  plan.phase="preview";
  plan.message="Review this retained group before reopening stopped sessions. No running game will close.";
}
#endif
} // namespace

#if _WIN32
bool ProfileRequestedByLiveProcess(std::string_view id) {
  if (!ValidId(id)) Fail("invalid_profile_id","The profile identifier is invalid.");
  Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));
  PROCESSENTRY32W entry{sizeof(entry)};
  if (!snapshot || !Process32FirstW(snapshot.value,&entry))
    Fail("process_unobservable","Could not inspect game processes before profile repair.");
  do {
    if (CompareStringOrdinal(entry.szExeFile,-1,L"prime.exe",-1,TRUE)!=CSTR_EQUAL) continue;
    Handle identity(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,entry.th32ProcessID));
    if (!identity) {
      if (GetLastError()==ERROR_INVALID_PARAMETER) continue;
      Fail("process_unobservable","A game process owner cannot be inspected before profile repair.");
    }
    if (WaitForSingleObject(identity.value,0)==WAIT_OBJECT_0 || !CurrentUserProcess(identity.value)) continue;
    const auto started=Started(identity.value);
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_QUERY_INFORMATION|PROCESS_VM_READ|SYNCHRONIZE,
                                FALSE,entry.th32ProcessID));
    if (!process) {
      if (WaitForSingleObject(identity.value,0)==WAIT_OBJECT_0) continue;
      Fail("process_unobservable","A current-user game's profile request cannot be inspected safely.");
    }
    if (Started(process.value)!=started)
      Fail("process_unobservable","A game process changed during profile repair inspection.");
    MaintenanceSession row;
    try { Route(process.value,row,false); }
    catch (...) {
      if (WaitForSingleObject(identity.value,0)==WAIT_OBJECT_0) continue;
      throw;
    }
    if (WaitForSingleObject(identity.value,0)==WAIT_OBJECT_0) continue;
    if (row.profile_id==id) return true;
  } while (Process32NextW(snapshot.value,&entry));
  if (GetLastError()!=ERROR_NO_MORE_FILES)
    Fail("process_unobservable","The game process inspection was incomplete.");
  return false;
}
std::vector<MaintenanceSession> ObserveInstallationSessions(const fs::path& root, const fs::path& game) {
  InstallationLease observed(root, game, false, true);
  return Inventory(root, observed.Directory(), observed.PhysicalIdentity(), true);
}
#endif
struct MaintenanceCoordinator::Impl {
  fs::path root;
  MaintenancePlan plan;
  std::string authorization, reviewed_recovery;
  bool reserved = false, continuation = false, imported = false, reopen_recovery = false;
  std::unique_ptr<InstallationLease> observation;
  std::vector<std::unique_ptr<InstallationLease>> working_directory_pins;
#if _WIN32
  std::unique_ptr<Gate> gate;
#endif
  void Notify(const MaintenanceProgress& cb) {
#if _WIN32
    if (reserved && !plan.recovery_id.empty()) SaveRecovery(root, *observation, plan);
#endif
    if (cb)
      cb(plan);
  }
};
MaintenanceCoordinator::MaintenanceCoordinator(const fs::path& root, const fs::path& game)
    : impl_(std::make_unique<Impl>()) {
  impl_->root = root;
  impl_->observation = std::make_unique<InstallationLease>(root, game, false, true);
  impl_->plan.game_directory = impl_->observation->Directory();
  impl_->plan.physical_identity = impl_->observation->PhysicalIdentity();
  Refresh();
}
MaintenanceCoordinator::~MaintenanceCoordinator() = default;
MaintenanceCoordinator::MaintenanceCoordinator(MaintenanceCoordinator&&) noexcept = default;
MaintenanceCoordinator& MaintenanceCoordinator::operator=(MaintenanceCoordinator&&) noexcept = default;
const MaintenancePlan& MaintenanceCoordinator::Plan() const noexcept { return impl_->plan; }
void MaintenanceCoordinator::Refresh() {
  if (impl_->reserved)
    Fail("invalid_operation", "A confirmed maintenance plan cannot be refreshed.");
#if _WIN32
  if (impl_->reopen_recovery)
    Fail("invalid_operation", "Review the retained restart intent again to refresh recovery.");
  impl_->plan.sessions = Inventory(impl_->root, impl_->plan.game_directory, impl_->plan.physical_identity);
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::SetReopen(bool reopen) {
  if (impl_->reserved)
    Fail("invalid_operation", "The restart selection is already confirmed.");
  for (auto& row : impl_->plan.sessions)
    row.reopen = reopen;
}
bool MaintenanceCoordinator::Reserved() const noexcept { return impl_->reserved; }
const std::string& MaintenanceCoordinator::Authorization() const noexcept { return impl_->authorization; }
void MaintenanceCoordinator::SelectStoppedForReopen() {
#if _WIN32
  if (!impl_->reserved || impl_->continuation)
    Fail("invalid_operation", "Only the confirmed owner can select stopped sessions for recovery.");
  impl_->gate->Authorize(impl_->authorization);
  if (impl_->reopen_recovery) {
    auto fresh=impl_->plan;
    RefreshRecoveryRows(fresh,Inventory(impl_->root,fresh.game_directory,fresh.physical_identity));
    impl_->plan=std::move(fresh); impl_->Notify({}); return;
  }
  for (auto& row : impl_->plan.sessions) {
    if (row.phase == "started" || row.phase == "ready" || row.restarted_process_id)
      continue;
    if (!Captured(row)) {
      row.reopen = true;
      row.phase = "stopped";
      row.message.clear();
    }
  }
  impl_->Notify({});
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::Release() {
  if (impl_->plan.phase == "closing" || impl_->plan.phase == "applying" || impl_->plan.phase == "restarting")
    Fail("invalid_operation", "Wait for maintenance work to finish before releasing its reservation.");
#if _WIN32
  impl_->gate.reset();
#endif
  impl_->authorization.clear();
  impl_->reserved = false;
  impl_->working_directory_pins.clear();
}
void MaintenanceCoordinator::Reserve() {
#if _WIN32
  if (impl_->reserved)
    Fail("invalid_operation", "This maintenance plan is already reserved.");
  if (impl_->reopen_recovery)
    Fail("invalid_operation", "Retained intent requires fresh reopen-only confirmation.");
  detail::CheckMaintenanceIntentCapacity(impl_->plan);
  (void)ExportPlan();
  auto gate = std::make_unique<Gate>(impl_->plan.game_directory);
  if (!gate->Lock(true))
    Fail("maintenance_busy", "Another maintenance operation owns this installation.");
  const auto current = Inventory(impl_->root, impl_->plan.game_directory, impl_->plan.physical_identity);
  if (current.size() != impl_->plan.sessions.size())
    Fail("sessions_changed", "The running sessions changed. Refresh before confirming.");
  for (std::size_t i = 0; i < current.size(); ++i) {
    const auto& a = current[i];
    const auto& b = impl_->plan.sessions[i];
    if (a.process_id != b.process_id || a.started != b.started || a.arguments != b.arguments ||
        a.working_directory != b.working_directory || a.profile_id != b.profile_id)
      Fail("sessions_changed", "The running sessions changed. Refresh before confirming.");
    if (a.phase == "needs-attention")
      Fail("maintenance_route_unknown", a.message);
  }
  std::vector<std::unique_ptr<InstallationLease>> pins;
  for (std::size_t i=0;i<current.size();++i) {
    auto pin = std::make_unique<InstallationLease>(impl_->root, current[i].working_directory, false, true);
    impl_->plan.sessions[i].working_directory_identity = pin->PhysicalIdentity();
    pins.push_back(std::move(pin));
  }
  impl_->working_directory_pins = std::move(pins);
  impl_->authorization = Token();
  gate->Write(impl_->authorization);
  impl_->gate = std::move(gate);
  impl_->reserved = true;
  impl_->plan.phase = "reserved";
  if (!impl_->plan.sessions.empty()) impl_->plan.recovery_id=Token();
  impl_->Notify({}); // Durable intent must exist before the first close request.
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::AdoptContinuation(std::string_view authorization) {
#if _WIN32
  if (impl_->reserved || impl_->reopen_recovery)
    Fail("invalid_operation", "The coordinator already owns a reservation.");
  auto gate = std::make_unique<Gate>(impl_->plan.game_directory);
  if (gate->Lock(false))
    Fail("maintenance_owner_exited", "The maintenance reservation is no longer held.");
  gate->Authorize(authorization);
  impl_->gate = std::move(gate);
  impl_->authorization = authorization;
  impl_->reserved = true;
  impl_->continuation = true;
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::Close(const MaintenanceProgress& progress, const std::atomic_bool* cancel,
                                   std::chrono::seconds timeout) {
#if _WIN32
  if (!impl_->reserved || impl_->continuation || impl_->reopen_recovery)
    Fail("invalid_operation", "Only a confirmed maintenance owner may close sessions.");
  detail::CheckMaintenanceIntentCapacity(impl_->plan);
  (void)ExportPlan();
  impl_->plan.phase = "closing";
  impl_->Notify(progress);
  std::vector<Handle> captured;
  captured.reserve(impl_->plan.sessions.size());
  for (auto& row : impl_->plan.sessions) {
    if (cancel && cancel->load()) {
      impl_->plan.phase = "cancelled";
      impl_->Notify(progress);
      return;
    }
    auto process = Captured(row);
    if (!process) {
      LogClose(impl_->root, row.process_id, "already-exited", nullptr, captured.empty());
      row.phase = "stopped";
      captured.emplace_back();
      impl_->Notify(progress);
      continue;
    }
    detail::CloseRequest closing{row.process_id};
    SetLastError(ERROR_SUCCESS);
    closing.enum_ok = EnumWindows(CloseWindow, reinterpret_cast<LPARAM>(&closing)) != FALSE;
    if (!closing.enum_ok)
      closing.enum_error = GetLastError();
    LogClose(impl_->root, row.process_id, "request", &closing, captured.empty());
    row.phase = closing.posted ? "closing" : "close-failed";
    if (!closing.posted) {
      if (closing.eligible)
        row.message = "Windows could not send the close request. Close the game manually.";
      else if (!closing.enum_ok)
        row.message = "Windows could not list the game windows. Close the game manually.";
      else
        row.message = "The game has no available window to request a normal close. Close it manually.";
    }
    captured.push_back(std::move(process));
    impl_->Notify(progress);
  }
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (true) {
    bool active = false;
    for (std::size_t i = 0; i < captured.size(); ++i) {
      auto& row = impl_->plan.sessions[i];
      if (!captured[i] || row.phase == "stopped")
        continue;
      const auto result = WaitForSingleObject(captured[i].value, 0);
      if (result == WAIT_TIMEOUT)
        active = true;
      else if (result == WAIT_OBJECT_0) {
        LogClose(impl_->root, row.process_id, "exited");
        row.phase = "stopped";
        row.message.clear();
        impl_->Notify(progress);
      } else {
        LogClose(impl_->root, row.process_id, "wait-failed", nullptr, false, GetLastError());
        row.phase = impl_->plan.phase = "close-failed";
        row.message = impl_->plan.message = "Could not confirm that a game exited. Close it manually and retry.";
        impl_->Notify(progress);
        Fail("process_unobservable", row.message);
      }
    }
    if (!active) {
      impl_->plan.phase = "stopped";
      impl_->Notify(progress);
      return;
    }
    if (cancel && cancel->load()) {
      impl_->plan.phase = "cancelled";
      impl_->Notify(progress);
      return;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      for (const auto& row : impl_->plan.sessions)
        if (row.phase != "stopped")
          LogClose(impl_->root, row.process_id, "timeout");
      impl_->plan.phase = "close-failed";
      impl_->plan.message = "Some games are still running. Close them, then retry. Nothing was installed.";
      impl_->Notify(progress);
      Fail("sessions_running", impl_->plan.message);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::WithStoppedInstallation(const std::function<void(const InstallationLease&)>& action,
                                                     const MaintenanceProgress& progress) {
  if (!impl_->reserved || impl_->reopen_recovery)
    Fail("invalid_operation", "The maintenance plan is not confirmed.");
#if _WIN32
  if (!Inventory(impl_->root, impl_->plan.game_directory, impl_->plan.physical_identity).empty())
    Fail("sessions_running", "Close every game using this installation before applying maintenance.");
  InstallationLease lease(impl_->root, impl_->plan.game_directory, true, false, impl_->authorization);
  CheckInstallationReady(impl_->root, impl_->plan.game_directory);
  if (!Inventory(impl_->root, impl_->plan.game_directory, impl_->plan.physical_identity).empty())
    Fail("sessions_running", "A game started before maintenance acquired exclusive access.");
  impl_->plan.phase = "applying";
  impl_->Notify(progress);
  action(lease);
  impl_->plan.phase = "applied";
  impl_->Notify(progress);
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::Restart(const MaintenanceProgress& progress, bool retry_failed_only) {
#if _WIN32
  if (!impl_->reserved)
    Fail("invalid_operation", "The maintenance plan is not confirmed.");
  impl_->gate->Authorize(impl_->authorization);
  impl_->plan.phase = "restarting";
  impl_->Notify(progress);
  for (auto& row : impl_->plan.sessions) {
    if (!row.reopen || row.phase == "started" || row.phase == "ready" ||
        (retry_failed_only && row.phase != "restart-failed"))
      continue;
    // A producer continuation cannot outlive the controller that authorized it.
    // Loss of the reservation stops the whole queue, rather than becoming one
    // failed row followed by more attempted launches.
    impl_->gate->Authorize(impl_->authorization);
    try {
      if (impl_->reopen_recovery) {
        auto fresh=impl_->plan;
        RefreshRecoveryRows(fresh,Inventory(impl_->root,impl_->plan.game_directory,impl_->plan.physical_identity));
        const auto index=static_cast<std::size_t>(&row-impl_->plan.sessions.data());
        if (fresh.sessions[index].phase=="ready") {
          row=std::move(fresh.sessions[index]); impl_->Notify(progress); continue;
        }
      }
      if (row.restarted_process_id) {
        Handle child(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, row.restarted_process_id));
        if (child && WaitForSingleObject(child.value, 0) == WAIT_TIMEOUT) {
          if (!row.restarted_started || Started(child.value) == row.restarted_started) {
            row.message = "The previous launch is still running. Inspect it before retrying.";
            continue;
          }
        } else if (!child && GetLastError() != ERROR_INVALID_PARAMETER)
          Fail("process_unobservable", "The previous launch cannot be inspected safely.");
        row.restarted_process_id = 0;
        row.restarted_started = 0;
      }
      if (!impl_->reopen_recovery && Captured(row)) {
        row.message = "The original session is still running.";
        continue;
      }
      row.phase = "restarting";
      row.message.clear();
      impl_->Notify(progress);
      Args(row.arguments, row.profile_id);
      if (!row.profile_id.empty()) {
        const auto result = Json::parse(ExecuteCatalogRequest(Json{
            {"apiVersion", 2},
            {"operation", "launcher-launch"},
            {"root", Utf8(impl_->root)},
            {"id", row.profile_id},
            {"gameDirectory", Utf8(impl_->plan.game_directory)},
            {"maintenanceAuthorization", impl_->authorization},
            {"maintenanceArguments", row.arguments},
            {"maintenanceWorkingDirectory",
             Utf8(row.working_directory)}}.dump()));
        row.restarted_process_id = result.value("processId", 0u);
        if (row.restarted_process_id) {
          Handle child(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, row.restarted_process_id));
          if (child)
            row.restarted_started = Started(child.value);
        }
        if (!result.value("ok", false))
          Fail("restart_failed", result.at("error").value("message", std::string{"Profile launch failed."}));
        row.phase = "ready";
      } else {
        InstallationLease lease(impl_->root, impl_->plan.game_directory, false, false, impl_->authorization);
        CheckInstallationReady(impl_->root, impl_->plan.game_directory);
        if (!SamePath(fs::canonical(impl_->plan.game_directory / "prime.exe"), row.executable))
          Fail("installation_changed", "The restart executable route changed.");
        std::wstring command = Quote(row.executable.native());
        for (const auto& a : row.arguments)
          command += L" " + Quote(Path(a).native());
        auto environment = detail::MaintenanceChildEnvironment(impl_->authorization);
        StartupJob startup;
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(row.executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, environment.data(),
                            row.working_directory.c_str(), &startup.startup.StartupInfo, &child))
          Fail("launch_failed", "Windows could not restart the ordinary session.");
        Handle process(child.hProcess), thread(child.hThread);
        row.restarted_process_id = child.dwProcessId;
        row.restarted_started = Started(process.value);
        try { impl_->Notify(progress); }
        catch (...) { TerminateProcess(process.value,190); throw; }
        Handle admitted(
            CreateEventW(nullptr, TRUE, FALSE, AdmissionEvent(impl_->authorization, child.dwProcessId).c_str()));
        if (!admitted || GetLastError() == ERROR_ALREADY_EXISTS) {
          TerminateProcess(process.value, 190);
          Fail("launch_failed", "Could not bind ordinary startup admission.");
        }
        if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
          TerminateProcess(process.value, 190);
          Fail("launch_failed", "Could not resume the ordinary session.");
        }
        HANDLE wait[]{admitted.value, process.value};
        const auto outcome = WaitForMultipleObjects(2, wait, FALSE, 60000);
        if (outcome != WAIT_OBJECT_0)
          Fail("ordinary_startup_unconfirmed",
               outcome == WAIT_OBJECT_0 + 1
                   ? "The ordinary game exited during startup."
                   : "The ordinary game did not confirm installation admission. Inspect it before retrying.");
        startup.Admit();
        row.phase = "started";
      }
    } catch (const std::exception& error) {
      row.phase = "restart-failed";
      row.message = detail::MaintenanceDiagnostic(error.what());
    }
    impl_->Notify(progress);
  }
  impl_->plan.phase = std::any_of(impl_->plan.sessions.begin(), impl_->plan.sessions.end(),
                                  [](const auto& r) { return r.phase == "restart-failed"; })
                          ? "restart-failed"
                          : "complete";
  impl_->Notify(progress);
#else
  Fail("unsupported_platform", "Session maintenance is not qualified for this platform.");
#endif
}
std::string MaintenanceCoordinator::ExportPlan() const { return detail::SerializeMaintenancePlan(impl_->plan); }
void MaintenanceCoordinator::ImportPlan(std::string_view serialized) {
  ImportPlanImpl(serialized, true);
}
void MaintenanceCoordinator::ImportContinuationResult(std::string_view serialized) {
  if (!impl_->reserved || impl_->continuation || impl_->reopen_recovery)
    Fail("invalid_operation", "Only the confirmed controller may receive continuation results.");
  ImportPlanImpl(serialized, false);
}
void MaintenanceCoordinator::ImportPlanImpl(std::string_view serialized, bool retain) {
  if (impl_->reopen_recovery)
    Fail("invalid_operation", "A recovery preview cannot import shutdown or replacement intent.");
  auto plan = Decode(serialized);
  detail::CheckMaintenanceIntentCapacity(plan);
  if (plan.game_directory != impl_->plan.game_directory || plan.physical_identity != impl_->plan.physical_identity)
    Fail("installation_changed", "The restart plan belongs to a different installation.");
  if (impl_->reserved && (!impl_->continuation || impl_->imported)) {
    if (plan.recovery_id != impl_->plan.recovery_id)
      Fail("invalid_maintenance_plan", "The retained restart intent changed.");
    if (plan.sessions.size() != impl_->plan.sessions.size())
      Fail("invalid_maintenance_plan", "The confirmed restart targets changed.");
    for (std::size_t i = 0; i < plan.sessions.size(); ++i) {
      const auto& a = plan.sessions[i];
      const auto& b = impl_->plan.sessions[i];
      if (a.process_id != b.process_id || a.started != b.started || a.executable != b.executable ||
          a.working_directory != b.working_directory || a.arguments != b.arguments || a.profile_id != b.profile_id ||
          a.reopen != b.reopen || a.label != b.label || a.working_directory_identity != b.working_directory_identity)
        Fail("invalid_maintenance_plan", "The confirmed restart targets changed.");
    }
  }
  if (impl_->reserved && impl_->continuation && !impl_->imported) {
    std::vector<std::unique_ptr<InstallationLease>> pins;
    for (const auto& row : plan.sessions)
      pins.push_back(std::make_unique<InstallationLease>(impl_->root, row.working_directory, false, true));
    impl_->working_directory_pins = std::move(pins);
  }
  impl_->plan = std::move(plan);
  impl_->imported = true;
  if (retain)
    impl_->Notify({});
}
std::vector<MaintenanceRecoveryIntent> MaintenanceCoordinator::InterruptedReopenIntents() const {
#if _WIN32
  std::vector<std::pair<fs::file_time_type,MaintenanceRecoveryIntent>> found;
  const auto prefix=RecoveryPrefix(*impl_->observation);
  for (const auto& file:fs::directory_iterator(impl_->root/".locks")) {
    const auto name=file.path().filename().string();
    if (!name.starts_with(prefix) || !name.ends_with(".bin")) continue;
    const auto id=name.substr(prefix.size(),name.size()-prefix.size()-4);
    if (!TokenShape(id)) continue;
    if (found.size()>=256) Fail("size_limit","Too many interrupted restart groups need inspection.");
    MaintenanceRecoveryIntent intent; intent.id=id;
    try {
      const auto record=ReadRecovery(file.path(),*impl_->observation);
      const auto plan=RecoveryPlan(record,*impl_->observation,id);
      if (record.at("resolved").get<bool>()) continue;
      intent.phase=plan.phase; intent.session_count=plan.sessions.size();
    } catch (const std::exception& error) { intent.problem=detail::MaintenanceDiagnostic(error.what()); }
    std::error_code error;
    const auto modified=fs::last_write_time(file.path(),error);
    found.emplace_back(error ? fs::file_time_type::min() : modified,std::move(intent));
  }
  std::sort(found.begin(),found.end(),[](const auto& a,const auto& b){return a.first>b.first;});
  std::vector<MaintenanceRecoveryIntent> result;
  for (auto& entry:found) result.push_back(std::move(entry.second));
  return result;
#else
  Fail("unsupported_platform","Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::ReviewInterruptedReopen(std::string_view recovery_id) {
#if _WIN32
  if (impl_->reserved) Fail("invalid_operation","Release current maintenance before reviewing interrupted sessions.");
  Gate gate(impl_->plan.game_directory);
  if (!gate.Lock(false)) Fail("maintenance_busy","Another maintenance owner is still active.");
  const auto record=ReadRecovery(RecoveryFile(impl_->root,*impl_->observation,recovery_id),*impl_->observation);
  if (record.value("resolved",false)) Fail("invalid_recovery_intent","This restart group has already completed.");
  auto plan=RecoveryPlan(record,*impl_->observation,recovery_id);
  for (const auto& row:plan.sessions) {
    InstallationLease cwd(impl_->root,row.working_directory,false,true);
    if (cwd.PhysicalIdentity()!=row.working_directory_identity)
      Fail("installation_changed","A retained working directory has changed. Inspect it before reopening.");
  }
  impl_->reviewed_recovery=detail::SerializeMaintenancePlan(plan);
  RefreshRecoveryRows(plan,Inventory(impl_->root,plan.game_directory,plan.physical_identity));
  impl_->plan=std::move(plan); impl_->reopen_recovery=true; impl_->imported=false;
#else
  Fail("unsupported_platform","Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::ReserveReopenRecovery() {
#if _WIN32
  if (impl_->reserved || !impl_->reopen_recovery)
    Fail("invalid_operation","Review interrupted sessions before confirming their reopening.");
  auto gate=std::make_unique<Gate>(impl_->plan.game_directory);
  if (!gate->Lock(true)) Fail("maintenance_busy","Another maintenance operation owns this installation.");
  const auto record=ReadRecovery(RecoveryFile(impl_->root,*impl_->observation,impl_->plan.recovery_id),*impl_->observation);
  auto fresh=RecoveryPlan(record,*impl_->observation,impl_->plan.recovery_id);
  if (record.value("resolved",false) || detail::SerializeMaintenancePlan(fresh)!=impl_->reviewed_recovery)
    Fail("sessions_changed","The retained group changed. Review interrupted sessions again.");
  RefreshRecoveryRows(fresh,Inventory(impl_->root,fresh.game_directory,fresh.physical_identity));
  std::vector<std::unique_ptr<InstallationLease>> pins;
  for (std::size_t i=0;i<fresh.sessions.size();++i) {
    auto& row=fresh.sessions[i]; const auto& approved=impl_->plan.sessions[i];
    if (row.phase!=approved.phase || row.restarted_process_id!=approved.restarted_process_id
        || row.restarted_started!=approved.restarted_started)
      Fail("sessions_changed","Running sessions changed. Review interrupted sessions again.");
    auto pin=std::make_unique<InstallationLease>(impl_->root,row.working_directory,false,true);
    if (pin->PhysicalIdentity()!=row.working_directory_identity)
      Fail("installation_changed","A retained working directory changed before confirmation.");
    pins.push_back(std::move(pin));
    if (row.phase!="ready") row.reopen=approved.reopen;
  }
  impl_->authorization=Token(); gate->Write(impl_->authorization);
  impl_->gate=std::move(gate); impl_->working_directory_pins=std::move(pins);
  impl_->plan=std::move(fresh); impl_->plan.phase="reserved"; impl_->reserved=true;
  impl_->Notify({});
#else
  Fail("unsupported_platform","Session maintenance is not qualified for this platform.");
#endif
}
void MaintenanceCoordinator::DiscardInterruptedReopen(std::string_view recovery_id) {
#if _WIN32
  if (impl_->reserved) Fail("invalid_operation","Release current maintenance before dismissing retained intent.");
  Gate gate(impl_->plan.game_directory);
  if (!gate.Lock(true)) Fail("maintenance_busy","Another maintenance owner is still active.");
  const auto file=RecoveryFile(impl_->root,*impl_->observation,recovery_id);
  { auto original=RecoveryHandle(file); }
  const auto retained=file.parent_path()/("reopen-dismissed-"+impl_->observation->Key()+"-"+std::string(recovery_id)+".bin");
  if (!MoveFileExW(file.c_str(),retained.c_str(),MOVEFILE_WRITE_THROUGH))
    Fail("write_failed","The restart intent could not be dismissed. Its evidence was preserved.");
#else
  Fail("unsupported_platform","Session maintenance is not qualified for this platform.");
#endif
}
std::string MaintenanceAuthorizationFromEnvironment() {
#if _WIN32
  wchar_t text[65]{};
  const auto n = GetEnvironmentVariableW(L"STFC_PROFILES_MAINTENANCE_TOKEN", text, 65);
  if (!n)
    return {};
  if (n != 64)
    Fail("maintenance_busy", "The launch maintenance authorization is invalid.");
  std::string token;
  for (DWORD i = 0; i < n; ++i) {
    if (text[i] > 127)
      Fail("maintenance_busy", "The launch maintenance authorization is invalid.");
    token += static_cast<char>(text[i]);
  }
  if (!TokenShape(token))
    Fail("maintenance_busy", "The launch maintenance authorization is invalid.");
  return token;
#else
  return {};
#endif
}
namespace detail {
struct MaintenanceAdmission::Impl {
#if _WIN32
  std::unique_ptr<Gate> gate;
#endif
};
MaintenanceAdmission::MaintenanceAdmission(const fs::path& game, std::string_view authorization)
    : impl_(std::make_unique<Impl>()) {
#if _WIN32
  impl_->gate = std::make_unique<Gate>(game);
  if (!impl_->gate->Lock(false))
    impl_->gate->Authorize(authorization);
  else if (!authorization.empty())
    Fail("maintenance_owner_exited", "The maintenance reservation has ended. Launch normally when ready.");
#else
  if (!authorization.empty())
    Fail("unsupported_platform", "Maintenance authorization is not supported on this platform.");
#endif
}
MaintenanceAdmission::~MaintenanceAdmission() = default;
#if _WIN32
void SignalMaintenanceAdmission(std::string_view authorization) {
  if (!TokenShape(authorization))
    return;
  Handle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, AdmissionEvent(authorization, GetCurrentProcessId()).c_str()));
  if (event)
    SetEvent(event.value);
}
std::vector<wchar_t> MaintenanceChildEnvironment(std::string_view authorization) {
  if (!authorization.empty() && !TokenShape(authorization))
    Fail("maintenance_busy", "Invalid child maintenance authorization.");
  auto source = GetEnvironmentStringsW();
  if (!source)
    Fail("launch_failed", "Could not prepare the child environment.");
  std::vector<std::wstring> rows;
  try {
    for (const wchar_t* p = source; *p; p += wcslen(p) + 1) {
      std::wstring row(p);
      if (row.size() > 32768 || rows.size() > 32768)
        Fail("size_limit", "The child environment is too large.");
      const auto equal = row.find(L'=', row.starts_with(L"=") ? 1 : 0);
      if (equal != row.npos && CompareStringOrdinal(row.c_str(), static_cast<int>(equal),
                                                    L"STFC_PROFILES_MAINTENANCE_TOKEN", -1, TRUE) == CSTR_EQUAL)
        continue;
      rows.push_back(std::move(row));
    }
  } catch (...) {
    FreeEnvironmentStringsW(source);
    throw;
  }
  FreeEnvironmentStringsW(source);
  if (!authorization.empty())
    rows.push_back(L"STFC_PROFILES_MAINTENANCE_TOKEN=" + std::wstring(authorization.begin(), authorization.end()));
  std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
  });
  std::vector<wchar_t> out;
  for (const auto& row : rows) {
    out.insert(out.end(), row.begin(), row.end());
    out.push_back(0);
  }
  out.push_back(0);
  if (out.size() > 1024 * 1024)
    Fail("size_limit", "The child environment is too large.");
  return out;
}
#endif
} // namespace detail
#if _WIN32
std::vector<wchar_t> MaintenanceChildEnvironment(std::string_view authorization) {
  return detail::MaintenanceChildEnvironment(authorization);
}
#endif
} // namespace stfc::profiles
