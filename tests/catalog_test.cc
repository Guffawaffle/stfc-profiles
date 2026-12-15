#include "stfc_profiles/catalog.h"
#include "stfc_profiles/identity.h"
#include "stfc_profiles/browser_launch.h"
#include "stfc_profiles/prefs_store.h"
#include "stfc_profiles/session.h"
#include "stfc_profiles/profile_label.h"
#include "../src/catalog_error.h"
#include "../src/process_activity.h"
#if __APPLE__
#include "../src/prefs_crypto.h"
#endif
#include <nlohmann/json.hpp>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if _WIN32
#include <Windows.h>
#include <shlobj.h>
#else
#include <cstdlib>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif
using namespace stfc::profiles;
using Json=nlohmann::json;
namespace {
namespace fs=std::filesystem;
void Check(bool condition,const std::string& message) { if (!condition) throw std::runtime_error(message); }
template<class Action> void Throws(Action action,const char* message)
{ try { action(); } catch (const std::exception&) { return; } throw std::runtime_error(message); }
std::string FixtureBytes(const fs::path& path)
{
  std::ifstream input(path,std::ios::binary);Check(bool(input),"synthetic fixture file unavailable");
  return {std::istreambuf_iterator<char>(input),{}};
}
struct Fixture {
  fs::path root;
  std::vector<std::string> created_ids;
  Fixture() {
#if _WIN32
    wchar_t directory[MAX_PATH+1]{},file[MAX_PATH+1]{};
    const auto length=GetTempPathW(MAX_PATH+1,directory);
    Check(length>0 && length<=MAX_PATH,"temporary directory unavailable");
    Check(GetTempFileNameW(directory,L"spc",0,file)!=0,"temporary test path unavailable");
    root=file;fs::remove(root);fs::create_directory(root);
#else
    char directory[]="/tmp/stfc-profiles-catalog-XXXXXX";
    Check(mkdtemp(directory)!=nullptr,"temporary directory unavailable");root=directory;
#endif
  }
  ~Fixture() {
#if __APPLE__
    for (const auto& id:created_ids) { try { detail::EraseProtectedPrefsIdentity(id); } catch (...) {} }
#endif
    std::error_code error;fs::remove_all(root,error);
  }
  std::string RootText() const { const auto bytes=root.u8string();return {bytes.begin(),bytes.end()}; }
  Json Call(Json request) {
    if (!request.contains("apiVersion")) request["apiVersion"]=1;request["root"]=RootText();
    return Json::parse(ExecuteCatalogRequest(request.dump()));
  }
  Json Create(const char* name) {
    auto response=Call({{"operation","create"},{"name",name}});
    Check(response.value("ok",false),response.dump());created_ids.push_back(response.at("profile").at("id").get<std::string>());return response.at("profile");
  }
  Json Find(const std::string& id,bool archived=false) {
    const auto response=Call({{"operation","list"},{"archived",archived}});
    Check(response.value("ok",false),response.dump());
    for (const auto& profile:response.at("profiles")) if (profile.at("id")==id) return profile;
    throw std::runtime_error("synthetic profile not found");
  }
  Json Mutate(const char* operation,const std::string& id,bool archived=false) {
    return Call({{"operation",operation},{"id",id},{"archived",archived},
                 {"permanent",std::string_view(operation)=="delete"},{"expectedRevision",Find(id,archived).at("revision")}});
  }
};
void ProcessActivityArguments()
{
  const auto id = std::string(32, 'a');
  const auto rejected = [](auto action) {
    try { action(); } catch (const std::exception&) { return; }
    throw std::runtime_error("ambiguous process arguments were accepted");
  };
  Check(detail::ActivityProfile({}).empty(), "empty arguments were not ordinary");
  Check(detail::ActivityProfile({"--tracking_payload", "opaque -stfc-profile token", "--xsolla-locale", "en-US"}).empty(),
    "opaque official-launcher value became a profile selector");
  Check(detail::ActivityProfile({"--unknown-flag", "-stfc-profile", id}) == id,
    "unrelated restart flags hid an explicit named request");
  Check(detail::ActivityProfile({"-stfc-profile", id, "-logFile", "/fixture/Player.log",
    "-stfc-profile-browser", "chrome", "-stfc-profile-browser-mode", "isolated"}) == id,
    "a named launch with an explicit browser could not be observed");
  for (const auto& arguments : std::vector<std::vector<std::string>>{
      {"-stfc-profile"}, {"-stfc-profile", "invalid"}, {"-stfc-profile", id, "-stfc-profile", id},
      {"-stfc-profile=" + id}, {"--tracking_payload"}, {"-stfc-profile-browser", "chrome"},
      {"-logFile", "-stfc-profile", id},
      {"-stfc-profile", id, "-stfc-profile-browser-mode", "isolated"},
      {"-stfc-profile", id, "-stfc-profile-browser", "chrome", "-stfc-profile-browser-mode", "invalid"}})
    rejected([&] { (void)detail::ActivityProfile(arguments); });
  const std::string executable = "/fixture/game/Star Trek Fleet Command";
  const auto block = [&](std::string_view path, std::string_view label, const std::vector<std::string>& arguments) {
    const int argc = static_cast<int>(arguments.size()) + 1;
    std::string bytes(sizeof(argc), '\0'); std::memcpy(bytes.data(), &argc, sizeof(argc));
    bytes += path;
    bytes.append(8 - path.size() % 8, '\0');
    bytes += label; bytes += '\0';
    for (const auto& argument : arguments) { bytes += argument; bytes += '\0'; }
    bytes += "-stfc-profile"; bytes += '\0'; bytes += id; bytes += '\0'; // Environment is not argv.
    return bytes;
  };
  const std::vector<std::string> arguments{"--tracking_payload", "", "-stfc-profile", id};
  for (std::size_t extra = 0; extra < 8; ++extra) {
    const auto path = executable + std::string(extra, 'x');
    Check(detail::MacActivityArguments(block(path, "./Game alias", arguments)) == arguments,
      "Mac observer rejected an alias or changed argv values");
    Check(detail::MacActivityArguments(block(path, "", {})).empty(), "empty argv[0] consumed the environment");
    Check(detail::MacActivityArguments(block(path, "", {executable})) == std::vector{executable},
      "empty argv[0] consumed the first argument");
  }
  rejected([&] { (void)detail::MacActivityArguments("short"); });
  rejected([&] { (void)detail::MacActivityArguments(block("", executable, {})); });
  auto bad_padding = block("a", executable, {}); bad_padding[sizeof(int) + 2] = 'x';
  rejected([&] { (void)detail::MacActivityArguments(bad_padding); });
  auto truncated = block(executable, executable, arguments); truncated.resize(sizeof(int) + executable.size());
  rejected([&] { (void)detail::MacActivityArguments(truncated); });
}
void LauncherStateAndSelection()
{
  Fixture f;
  const auto first = f.Create("Launcher A");
  const auto archived = f.Create("Launcher archived");
  const auto archived_id = archived.at("id").get<std::string>();
  Check(f.Mutate("archive", archived_id).value("ok", false), "archive fixture failed");
  const auto state = f.Call({{"apiVersion", 2}, {"operation", "launcher-state"}});
  Check(state.value("ok", false) && state.at("profiles").size() == 1
      && state.at("profiles")[0].at("id") == first.at("id")
      && state.at("profiles")[0].at("activity") == "stopped"
      && state.at("sessions").empty(), "launcher state mixed active/archive or session state");
  const auto archive_state = f.Call({{"apiVersion", 2}, {"operation", "launcher-state"}, {"archived", true}});
  Check(archive_state.at("profiles")[0].at("id") == archived.at("id"), "launcher archive selection ignored");
  const auto legacy = f.Call({{"operation", "launcher-state"}});
  Check(!legacy.value("ok", false) && legacy.at("error").at("code") == "api_version", "launcher accepted legacy API");
  const auto unbound = f.Call({{"apiVersion", 2}, {"operation", "launcher-launch"}, {"id", first.at("id")}});
  Check(!unbound.value("ok", false) && unbound.at("error").at("code") == "installation_required",
      "launcher used a saved installation instead of explicit selection");
  const auto id = first.at("id").get<std::string>();
  std::ofstream(f.root / "sessions" / (id + ".json")) << "broken receipt";
  const auto unknown = f.Call({{"apiVersion", 2}, {"operation", "launcher-state"}});
  Check(unknown.at("profiles")[0].at("activity") == "unavailable" && !unknown.at("issues").empty(),
      "unobservable session was presented as stopped");
  const auto broken_id = std::string(32, 'e');
  fs::create_directory(f.root / "profiles" / broken_id);
  std::ofstream(f.root / "profiles" / broken_id / "metadata.json") << "broken active metadata";
  auto damaged = f.Call({{"apiVersion", 2}, {"operation", "launcher-state"}, {"ensureDefault", true}});
  Check(damaged.value("ok", false) && damaged.at("profiles").size() == 1
      && damaged.at("profiles")[0].at("id") == first.at("id") && damaged.at("issues").size() >= 2,
      "default admission hid healthy profiles beside malformed active metadata");
  fs::rename(f.root / "profiles" / broken_id, f.root / "archives" / broken_id);
  damaged = f.Call({{"apiVersion", 2}, {"operation", "launcher-state"}, {"ensureDefault", true}});
  Check(damaged.value("ok", false) && damaged.at("profiles").size() == 1 && !damaged.at("issues").empty(),
      "default admission hid healthy profiles beside malformed archived metadata");
#if _WIN32
  Fixture existing;
  const auto ordinary = existing.Call({{"apiVersion", 2}, {"operation", "ensure-default"}});
  Check(ordinary.value("ok", false), "existing Default fixture failed");
  fs::create_directory(existing.root / "archives" / broken_id);
  std::ofstream(existing.root / "archives" / broken_id / "metadata.json") << "broken archive metadata";
  const auto retained = existing.Call({{"apiVersion", 2}, {"operation", "launcher-state"}, {"ensureDefault", true}});
  Check(retained.value("ok", false) && retained.at("profiles").size() == 1
      && retained.at("profiles")[0].at("id") == ordinary.at("profile").at("id"),
      "a malformed archive hid the existing Default identity");
#endif
}
void CatalogLocationIsReadOnly()
{
  const auto response=Json::parse(ExecuteCatalogRequest(Json{{"apiVersion",1},{"operation","catalog-location"}}.dump()));
  Check(response.value("ok",false),response.dump());
  const auto root=fs::u8path(response.at("catalogRoot").get<std::string>());
  Check(root==DefaultCatalogRoot(),"catalog location disagrees with the host root");
#if _WIN32
  PWSTR value=nullptr;
  Check(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_NO_PACKAGE_REDIRECTION,nullptr,&value)),"OS-user data path unavailable");
  const auto expected=fs::path(value)/"STFC Profiles";CoTaskMemFree(value);
  Check(root==expected,"profile root is redirected into a private package catalog");
#endif
  Fixture f;
  const auto rejected=f.Call({{"operation","catalog-location"}});
  Check(!rejected.value("ok",false)&&fs::is_empty(f.root),"read-only location request published catalog state");
}
void ProcessDiagnosticsRetainTheOriginalObservation()
{
  const CatalogError ordinary("busy", "The profile is in use.");
  Check(detail::CatalogErrorJson(ordinary)==Json{{"code","busy"},{"message","The profile is in use."}},
      "ordinary errors gained unrelated process diagnostics");
  ProcessInspectionDiagnostic observed;
  observed.stage="launch.suspended-child";observed.process_id=123;observed.expected_info_bytes=136;
  observed.proc_pidinfo=detail::CaptureProcessCall([] { errno=EACCES;return 0; });
  observed.kill=detail::CaptureProcessCall([] { return 0; });
  errno=EINVAL;
  const CatalogError failure("process_unobservable","A session process could not be inspected safely.",observed);
  Check(std::string(failure.what())=="A session process could not be inspected safely.",
      "process details changed the concise user message");
  const Json expected{{"code","process_unobservable"},{"message",failure.what()},
      {"diagnostics",{{"schemaVersion",1},{"platform","macos"},{"stage","launch.suspended-child"},
          {"processId",123},{"procPidinfo",{{"result",0},{"errno",EACCES},{"expectedBytes",136}}},
          {"kill",{{"result",0},{"errno",0}}}}}};
  Check(detail::CatalogErrorJson(failure)==expected,"later calls overwrote process inspection evidence");
  CatalogError copied=failure;CatalogError moved=std::move(copied);
  Check(detail::CatalogErrorJson(moved)==expected,"exception transfer discarded process diagnostics");
  const auto early=moved.ProcessDiagnostic()->Description();
  Check(early.find("stage=launch.suspended-child processId=123")!=std::string::npos
      && early.find("proc_pidinfo.result=0 errno="+std::to_string(EACCES))!=std::string::npos
      && early.find("kill.result=0 errno=0")!=std::string::npos
      && early.find("proc_pidpath")==std::string::npos,
      "early startup text lost its original numeric observations or invented an unattempted call");
  observed.kill=detail::CaptureProcessCall([] { errno=EPERM;return -1; });
  Check(detail::CatalogErrorJson(CatalogError("process_unobservable",failure.what(),observed))
      .at("diagnostics").at("kill")==Json{{"result",-1},{"errno",EPERM}},
      "permission-denied liveness evidence was lost");
  observed.stage="launch.readiness.child";
  observed.proc_pidinfo=detail::CaptureProcessCall([] { return 136; });
  observed.kill.reset();
  observed.proc_pidpath=detail::CaptureProcessCall([] { errno=ENOENT;return -1; });
  errno=ERANGE;
  const auto path=detail::CatalogErrorJson(CatalogError("process_unobservable",
      "A session executable path could not be inspected safely.",observed)).at("diagnostics");
  Check(path.at("stage")=="launch.readiness.child" && !path.contains("kill")
      && path.at("procPidinfo")==Json{{"result",136},{"errno",0},{"expectedBytes",136}}
      && path.at("procPidpath")==Json{{"result",-1},{"errno",ENOENT}},
      "path failure lost its stage or original syscall observations");
  const auto path_text=observed.Description();
  Check(path_text.find("proc_pidpath.result=-1 errno="+std::to_string(ENOENT))!=std::string::npos
      && path_text.find("kill.result")==std::string::npos,
      "early startup path text lost the captured error or invented a liveness call");
}
void LabelsAreExplicitAndAdvisory()
{
  Fixture f;const auto profile=f.Create("Label sample");const auto id=profile.at("id").get<std::string>();
  const auto directory=fs::u8path(profile.at("directory").get<std::string>());
  const auto marker=directory/ProfileLabelFilename("Label sample");
  const auto metadata=FixtureBytes(directory/"metadata.json");
  const auto marker_bytes=FixtureBytes(marker);const auto marker_data=Json::parse(marker_bytes);
  Check(marker_data.at("profileId")==id && marker_data.at("displayName")=="Label sample",
      "new profile omitted its advisory label identity");
  fs::remove(marker);
  const auto listed=f.Call({{"operation","list"}});
  const auto paths=f.Call({{"operation","paths"},{"id",id}});
  Check(listed.value("ok",false) && paths.value("ok",false) && !fs::exists(marker),
      "read-only catalog discovery wrote an advisory label");
  for(const auto& request:std::vector<Json>{
      {{"operation","label"},{"id",id}},
      {{"operation","label"},{"id",id},{"expectedRevision","stale"}}}) {
    const auto refused=f.Call(request);
    Check(!refused.value("ok",false) && !fs::exists(marker),"label ignored revision admission");
  }
  const auto labelled=f.Call({{"operation","label"},{"id",id},{"expectedRevision",profile.at("revision")}});
  Check(labelled.value("ok",false) && !labelled.contains("labelWarning")
      && labelled.at("profile")==profile && FixtureBytes(marker)==marker_bytes
      && FixtureBytes(directory/"metadata.json")==metadata,
      "explicit label changed catalog identity/metadata or omitted its marker");
  std::ofstream(marker,std::ios::trunc|std::ios::binary)<<"unrelated player note\n";
  const auto refused=f.Call({{"operation","label"},{"id",id},{"expectedRevision",profile.at("revision")}});
  Check(refused.value("ok",false) && !refused.value("labelWarning",std::string{}).empty()
      && FixtureBytes(marker)=="unrelated player note\n" && f.Find(id)==profile,
      "advisory label conflict overwrote foreign data or invalidated the profile");
  fs::remove(marker);
  auto archive=f.Mutate("archive",id);Check(archive.value("ok",false),archive.dump());
  const auto archived=f.Find(id,true);const auto archived_marker=f.root/"archives"/id/marker.filename();
  const auto archived_label=f.Call({{"operation","label"},{"id",id},{"archived",true},
      {"expectedRevision",archived.at("revision")}});
  Check(archived_label.value("ok",false) && archived_label.at("profile")==archived
      && FixtureBytes(archived_marker)==marker_bytes,"archived label lost its ID or changed metadata");
  fs::remove(archived_marker);
  const auto restored=f.Mutate("restore",id,true);
  Check(restored.value("ok",false) && FixtureBytes(marker)==marker_bytes
      && FixtureBytes(directory/"metadata.json")==metadata,"restore did not retain its label/metadata identity");
}
void BrowserChoicesAreExplicitAndClosed()
{
  Check(!ParseBrowserLaunchOptions(std::nullopt,std::nullopt),"omitted browser options changed legacy launch selection");
  for(const auto app:{BrowserApp::kChrome,BrowserApp::kEdge}) {
    const auto token=BrowserAppToken(app);
    const auto isolated=ParseBrowserLaunchOptions(token,std::nullopt);
    Check(isolated && isolated->app==app && isolated->mode==BrowserMode::kIsolated,"explicit browser did not default to isolated mode");
    for(const auto mode:{BrowserMode::kIsolated,BrowserMode::kIncognitoTest}) {
      const auto parsed=ParseBrowserLaunchOptions(token,BrowserModeToken(mode));
      Check(parsed && parsed->app==app && parsed->mode==mode,"typed browser option round trip changed its selection");
    }
  }
  for(const auto* app:{"","Chrome","safari","chrome --incognito"})
    Throws([&]{ParseBrowserLaunchOptions(app,std::nullopt);},"unsupported browser token was accepted");
  for(const auto* mode:{"","private","Incognito-test","isolated --new-window"})
    Throws([&]{ParseBrowserLaunchOptions("chrome",mode);},"unsupported browser mode was accepted");
  Throws([]{ParseBrowserLaunchOptions(std::nullopt,"incognito-test");},"browser mode was accepted without a browser");
  const auto arguments=[](std::initializer_list<std::string_view> input) {
    const std::vector<std::string_view> values(input);return ParseBrowserLaunchArguments(values);
  };
  Check(!arguments({"-logFile","/synthetic/log","-stfc-profile","00000000000000000000000000000000"}),
        "unrelated game arguments selected a browser");
  const auto parsed=arguments({"-logFile","/synthetic/log","-stfc-profile-browser","edge",
      "-stfc-profile-browser-mode","incognito-test"});
  Check(parsed && parsed->app==BrowserApp::kEdge && parsed->mode==BrowserMode::kIncognitoTest,
        "exact game browser flags lost their typed selection");
  Throws([&]{arguments({"-stfc-profile-browser"});},"missing game browser value was accepted");
  Throws([&]{arguments({"-stfc-profile-browser","chrome","-stfc-profile-browser-mode"});},"missing game mode value was accepted");
  Throws([&]{arguments({"-stfc-profile-browser-mode","isolated"});},"game mode without a browser was accepted");
  Throws([&]{arguments({"-stfc-profile-browser","chrome","-stfc-profile-browser","edge"});},"duplicate game browser flags were accepted");
  Throws([&]{arguments({"-stfc-profile-browser","chrome","-stfc-profile-browser-mode","isolated",
      "-stfc-profile-browser-mode","incognito-test"});},"duplicate game mode flags were accepted");
  const std::string url="https://example.invalid/sign-in?state=a%2Bb&return=stfc%3A%2F%2Fok&scope=a%20b";
  const auto profile=fs::path("/synthetic/profile with spaces");
  for(const auto app:{BrowserApp::kChrome,BrowserApp::kEdge}) {
    const auto isolated=BuildMacBrowserCommand({app,BrowserMode::kIsolated},profile,url);
    const auto data=profile/(app==BrowserApp::kChrome?"browser-chrome":"browser-edge");
    Check(isolated==std::vector<std::string>{std::string(BrowserExecutablePath(app)),"--user-data-dir="+data.string(),
        "--no-first-run","--disable-background-mode","--new-window",url},"isolated browser argv changed data ownership or URL bytes");
    const auto experiment=BuildMacBrowserCommand({app,BrowserMode::kIncognitoTest},profile,url);
    Check(experiment==std::vector<std::string>{"/usr/bin/open","-n","-a",std::string(BrowserApplicationPath(app)),
        "--args",app==BrowserApp::kChrome?"--incognito":"--inprivate",url},
        "private experiment used a data directory, omitted a fresh opener instance or changed URL bytes");
  }
  Check(IsSafeBrowserUrl(std::u16string(url.begin(),url.end())),"UTF-16 URL validation disagreed with safe ASCII URL");
  for(const auto& unsafe:std::vector<std::string>{"http://example.invalid/","https://example.invalid/\nnext",
      "https://example.invalid/\tvalue","https://example.invalid/\"quoted",std::string("https://example.invalid/\0tail",29)}) {
    Check(!IsSafeBrowserUrl(std::string_view(unsafe)),"unsafe browser URL was accepted");
    Throws([&]{BuildMacBrowserCommand({BrowserApp::kChrome,BrowserMode::kIncognitoTest},profile,unsafe);},
        "unsafe URL reached the private browser command");
  }
  Throws([&]{BuildMacBrowserCommand({static_cast<BrowserApp>(99),BrowserMode::kIsolated},profile,url);},"invalid browser enum was accepted");
  Throws([&]{BuildMacBrowserCommand({BrowserApp::kChrome,static_cast<BrowserMode>(99)},profile,url);},"invalid browser mode enum was accepted");
}
void BrowserCatalogOptionsFailBeforeStorage()
{
  Fixture f;
  for(const auto& request:std::vector<Json>{
      {{"operation","list"},{"browser","chrome"}},{{"operation","create"},{"name","Unused"},{"browser","edge"}},
      {{"operation","launch-ordinary"},{"browser","chrome"}},{{"operation","launch"},{"browser",false}},
      {{"operation","launch"},{"browser",Json::array()}},{{"operation","launch"},{"browser","safari"}},
      {{"operation","launch"},{"browser","chrome"},{"browserMode",0}},
      {{"operation","launch"},{"browser","edge"},{"browserMode","private"}},
      {{"operation","launch"},{"browserMode","incognito-test"}}}) {
    const auto denied=f.Call(request);
    Check(!denied.value("ok",false) && denied.at("error").at("code")=="invalid_request" && fs::is_empty(f.root),
          "invalid browser selection touched the catalog or escaped typed validation");
  }
#if _WIN32
  for(const auto* app:{"chrome","edge"}) for(const auto* mode:{"isolated","incognito-test"}) {
    const auto denied=f.Call({{"operation","launch"},{"browser",app},{"browserMode",mode}});
    Check(!denied.value("ok",false) && denied.at("error").at("code")=="platform_unavailable" && fs::is_empty(f.root),
          "Mac browser options affected a Windows catalog or launch");
  }
#endif
}
#if _WIN32
void NativeApiProjectsTypedDefault()
{
  Fixture f;wchar_t executable[32768]{};
  Check(GetModuleFileNameW(nullptr,executable,32768)>0,"native API fixture path unavailable");
  const auto module=LoadLibraryExW((fs::path(executable).parent_path()/"stfc-profiles-native.dll").c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
  Check(module!=nullptr,"native catalog API unavailable");
  struct Unload { HMODULE module; ~Unload(){ FreeLibrary(module); } } unload{module};
  using Request=int(__cdecl*)(const char*,char**);using Free=void(__cdecl*)(void*);
  const auto call=reinterpret_cast<Request>(GetProcAddress(module,"stfc_profiles_catalog_request_v1"));
  const auto release=reinterpret_cast<Free>(GetProcAddress(module,"stfc_profiles_free_v1"));
  Check(call && release,"stable catalog allocation ABI is missing");
  const auto request=Json{{"apiVersion",2},{"operation","ensure-default"},{"root",f.RootText()}}.dump();
  char* output=nullptr;Check(call(request.c_str(),&output)==0 && output,"native typed request failed allocation");
  struct Release { char* output; Free release; ~Release(){release(output);} } allocation{output,release};
  const auto response=Json::parse(output);
  Check(response.at("apiVersion")==2 && response.value("ok",false) && response.at("profile").at("kind")=="windows-user",response.dump());
  Check(f.Call({{"apiVersion",2},{"operation","resolve-default"}}).at("profile")==response.at("profile"),"native ABI and direct core disagree on shared Default identity");
}
void MakeSyntheticInstallation(const fs::path& directory)
{
  fs::create_directory(directory);fs::create_directory(directory/"prime_Data");
  for (const auto* file:{"prime.exe","GameAssembly.dll","UnityPlayer.dll"}) std::ofstream(directory/file)<<"synthetic";
  std::ofstream(directory/".version")<<"&game=270\n";
}
void InstallationRegistrationsBindPhysicalDirectories()
{
  Fixture f;const auto game=f.root/"registered-game";MakeSyntheticInstallation(game);
  auto registered=f.Call({{"apiVersion",2},{"operation","register-installation"},{"name","Primary"},{"gameDirectory",game.string()}});
  Check(registered.value("ok",false) && registered.at("created")==true,registered.dump());
  const auto installation=registered.at("installation");const auto id=installation.at("id").get<std::string>();
  const auto registration_file=f.root/"installations"/id/"metadata.json";
  std::ifstream registration_input(registration_file,std::ios::binary);
  const std::string registration_bytes{std::istreambuf_iterator<char>(registration_input),{}};
  registration_input.close();
  for(const auto& version:{Json(1.5),Json(std::uint64_t{4294967297})}){
    auto malformed=Json::parse(registration_bytes);malformed["schemaVersion"]=version;
    std::ofstream(registration_file,std::ios::binary)<<malformed.dump();
    const auto refused=f.Call({{"apiVersion",2},{"operation","installation-paths"},{"installationId",id}});
    Check(!refused.value("ok",false)&&refused.at("error").at("code")=="invalid_metadata",
          "Unsupported numeric installation schema was coerced to version one");
  }
  std::ofstream(registration_file,std::ios::binary)<<registration_bytes;
  Check(ValidId(id) && installation.at("state")=="available" && installation.at("physicalIdentity").get<std::string>().size()==64,"installation lacks stable physical binding");
  const auto baseline=f.Call({{"apiVersion",2},{"operation","installations"}});
  const auto root_finder=f.root/"installations"/".DS_Store", metadata_finder=registration_file.parent_path()/".DS_Store";
  for(const auto& file:{root_finder,metadata_finder}) std::ofstream(file)<<"synthetic Finder metadata";
  const auto finder_list=f.Call({{"apiVersion",2},{"operation","installations"}});
  Check(finder_list.at("installations")==baseline.at("installations") && finder_list.at("issues").empty()
      && finder_list.at("revision")==baseline.at("revision"),"Finder metadata changed registration discovery or revision");
  const auto finder_lookup=f.Call({{"apiVersion",2},{"operation","installation-paths"},{"installationId",id}});
  Check(finder_lookup.value("ok",false) && finder_lookup.at("installation")==installation,"Finder metadata blocked an existing installation lookup");
  const auto unknown=registration_file.parent_path()/"unexpected-file";
  std::ofstream(unknown)<<"synthetic unknown metadata";
  const auto refused_unknown=f.Call({{"apiVersion",2},{"operation","installation-paths"},{"installationId",id}});
  Check(!refused_unknown.value("ok",false) && refused_unknown.at("error").at("code")=="interrupted_write",
        "unknown installation metadata was ignored with Finder metadata");
  fs::remove(unknown);
  auto alias=(game/"..").lexically_normal()/game.filename();
  auto alias_name=alias.wstring();for (auto& ch:alias_name) ch=std::towupper(ch);
  const auto same=f.Call({{"apiVersion",2},{"operation","register-installation"},{"name","Different label"},{"gameDirectory",fs::path(alias_name).string()}});
  Check(same.value("ok",false) && same.at("created")==false && same.at("installation")==installation,"alias registration duplicated or retargeted original installation");
  for(const auto& file:{root_finder,metadata_finder})
    Check(fs::is_regular_file(file) && FixtureBytes(file)=="synthetic Finder metadata","registration lookup altered Finder metadata");
  const auto newer=f.Call({{"apiVersion",2},{"operation","create"},{"name","Bound account"},{"preferredInstallationId",id}});
  Check(newer.value("ok",false),newer.dump());
  auto account=newer.at("profile");const auto account_id=account.at("id").get<std::string>();
  Check(account.at("preferredInstallationId")==id && account.at("gameDirectory")==installation.at("gameDirectory"),"create did not atomically bind preferred registration");
  auto setup=f.Call({{"apiVersion",2},{"operation","ensure-default"}}).at("profile");
  const auto setup_id=setup.at("id").get<std::string>();
  const auto edit=f.Call({{"apiVersion",2},{"operation","edit"},{"id",setup_id},{"preferredInstallationId",id},{"expectedRevision",setup.at("revision")}});
  Check(edit.value("ok",false) && edit.at("profile").at("preferredInstallationId")==id,"Default could not bind selected registration");
  setup=edit.at("profile");
  const auto other=f.root/"different-game";MakeSyntheticInstallation(other);
  const auto mismatch=f.Call({{"apiVersion",2},{"operation","create"},{"name","No partial account"},{"preferredInstallationId",id},{"gameDirectory",other.string()}});
  Check(!mismatch.value("ok",false) && mismatch.at("error").at("code")=="installation_changed","contradictory registration/path published profile");
  const auto clear=f.Call({{"apiVersion",2},{"operation","edit"},{"id",setup_id},{"preferredInstallationId",""},{"gameDirectory",other.string()},{"expectedRevision",setup.at("revision")}});
  Check(clear.value("ok",false) && clear.at("profile").at("preferredInstallationId")==""
      && fs::u8path(clear.at("profile").at("gameDirectory").get<std::string>())==fs::canonical(other),"explicit clear-binding/path edit ignored the new path");
  const auto rebound=f.Call({{"apiVersion",2},{"operation","edit"},{"id",setup_id},{"preferredInstallationId",id},{"expectedRevision",clear.at("profile").at("revision")}});
  Check(rebound.value("ok",false),rebound.dump());setup=rebound.at("profile");
  const auto moved=f.root/"moved-game";fs::rename(game,moved);
  const auto stale=f.Call({{"apiVersion",2},{"operation","installation-paths"},{"installationId",id}});
  Check(stale.value("ok",false) && stale.at("installation").at("state")=="unknown" && stale.at("installation").at("gameDirectory")==installation.at("gameDirectory"),"missing installation silently changed registration");
  const auto moved_registration=f.Call({{"apiVersion",2},{"operation","register-installation"},{"name","Moved"},{"gameDirectory",moved.string()}});
  Check(!moved_registration.value("ok",false) && moved_registration.at("error").at("code")=="installation_unknown","registration silently relocated a saved installation");
  MakeSyntheticInstallation(game);
  const auto replaced=f.Call({{"apiVersion",2},{"operation","installation-paths"},{"installationId",id}});
  Check(replaced.value("ok",false) && replaced.at("installation").at("state")=="unknown","new folder at old path passed physical binding");
  const auto launch=f.Call({{"apiVersion",2},{"operation","launch-ordinary"},{"id",setup_id}});
  Check(!launch.value("ok",false) && launch.at("error").at("code")=="installation_changed","ordinary launch used a replacement installation");
  const auto isolated_launch=f.Call({{"apiVersion",2},{"operation","launch"},{"id",account_id}});
  Check(!isolated_launch.value("ok",false) && isolated_launch.at("error").at("code")=="installation_changed","isolated launch used a replacement installation");
  const auto select=f.Call({{"apiVersion",2},{"operation","edit"},{"id",setup_id},{"preferredInstallationId",id},{"expectedRevision",setup.at("revision")}});
  Check(!select.value("ok",false),"selection accepted a stale registration");
  const auto new_registration=f.Call({{"apiVersion",2},{"operation","register-installation"},{"name","Replacement"},{"gameDirectory",game.string()}});
  Check(new_registration.value("ok",false) && new_registration.at("installation").at("id")!=id,"explicit replacement did not receive a distinct registration ID");
  const auto listed=f.Call({{"apiVersion",2},{"operation","installations"}});
  Check(listed.at("installations").size()==2 && listed.at("issues").empty(),"registrations did not retain unknown original alongside deliberate new installation");
  Check(f.Call({{"apiVersion",2},{"operation","paths"},{"id",setup_id}}).at("profile").at("preferredInstallationId")==id,"replacement retargeted existing profile preference");
  Check(fs::is_empty(f.root/"sessions"),"registration generated game session authority");
}
struct OrdinaryChildren {
  std::vector<HANDLE> handles;
  ~OrdinaryChildren() {
    for (auto process:handles) {
      if (WaitForSingleObject(process,0)==WAIT_TIMEOUT) TerminateProcess(process,190);
      WaitForSingleObject(process,5000);CloseHandle(process);
    }
  }
  void Add(const Json& response) {
    const auto process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE|PROCESS_TERMINATE,FALSE,response.at("processId").get<DWORD>());
    Check(process!=nullptr,"ordinary synthetic child is not observable");handles.push_back(process);
  }
};
void OrdinaryLaunchDoesNotRequestIsolation()
{
  Fixture f;const auto profile=f.Call({{"apiVersion",2},{"operation","ensure-default"}}).at("profile");
  const auto id=profile.at("id").get<std::string>();
  const auto game=f.root/"ordinary-game";fs::create_directory(game);
  wchar_t executable[32768]{};Check(GetModuleFileNameW(nullptr,executable,32768)>0,"fixture executable unavailable");
  fs::copy_file(executable,game/"prime.exe");
  OrdinaryChildren children;
  for (int attempt=0;attempt<2;++attempt) {
    const auto launch=f.Call({{"apiVersion",2},{"operation","launcher-launch"},{"id",id},{"gameDirectory",game.string()}});
    Check(launch.value("ok",false),launch.dump());children.Add(launch);
    Check(launch.at("readiness")=="ordinary" && !launch.at("started").get<std::string>().empty()
      && fs::u8path(launch.at("executable").get<std::string>())==fs::canonical(game/"prime.exe"),"ordinary launch omitted exact process snapshot");
    const auto marker=game/("arguments-"+std::to_string(launch.at("processId").get<DWORD>())+".txt");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while (!fs::exists(marker) && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Check(fs::exists(marker),"ordinary child did not record its command line");
    std::ifstream stream(marker);std::string text{std::istreambuf_iterator<char>(stream),{}};
    Check(text.find("-stfc-profile")==std::string::npos && text.find("-logFile")==std::string::npos,"ordinary launch activated isolation or profile log routing");
    for (const auto& spelling : {game, fs::canonical(game)}) {
      const auto running=f.Call({{"apiVersion",2},{"operation","launcher-state"},{"gameDirectory",spelling.string()}});
      Check(running.at("ordinaryActivity")=="running" && running.at("profiles")[0].at("activity")=="running",
        "external ordinary activity was not exposed for " + spelling.string() + ": " + running.dump());
    }
    const auto duplicate=f.Call({{"apiVersion",2},{"operation","launcher-launch"},{"id",id},{"gameDirectory",game.string()}});
    Check(!duplicate.value("ok",false) && duplicate.at("error").at("code")=="already_running",
      "launcher did not recheck ordinary activity before spawning");
    std::ofstream(game/"ordinary-release")<<"release";
    Check(WaitForSingleObject(children.handles.back(),5000)==WAIT_OBJECT_0,"ordinary child failed to stop");
    const auto stopped=f.Call({{"apiVersion",2},{"operation","launcher-state"},{"gameDirectory",game.string()}});
    Check(stopped.at("ordinaryActivity")=="stopped", "closed ordinary process remained running");
    if (attempt==0) fs::remove(game/"ordinary-release");
  }
  Check(fs::is_empty(f.root/"sessions"),"ordinary launch published isolated session authority");
  Check(f.Call({{"apiVersion",2},{"operation","sessions"}}).at("sessions").empty(),"ordinary process falsely reported isolated readiness");
  Check(f.Call({{"apiVersion",2},{"operation","resolve-default"}}).at("profile")==profile,"ordinary launches changed persistent descriptor");
  Check(!fs::exists(f.root/".locks"/(id+".lock")) && !fs::exists(f.root/".locks"/(id+".data.lock")),"ordinary launch entered isolated writer/browser exclusion");
  std::ofstream(game/"ordinary-release")<<"release";
  for (auto handle:children.handles) Check(WaitForSingleObject(handle,5000)==WAIT_OBJECT_0,"ordinary child failed to stop");
}
void DefaultIsTypedMetadataOnly()
{
  Fixture f;
  for (const auto& version: {Json(2.5),Json(4294967298ull)}) {
    const auto rejected=f.Call({{"apiVersion",version},{"operation","ensure-default"}});
    Check(!rejected.value("ok",false) && rejected.at("error").at("code")=="api_version","malformed version entered typed catalog API");
  }
  const auto isolated=f.Create("Account");
  const auto isolated_before=fs::file_size(f.root/"profiles"/isolated.at("id").get<std::string>()/"metadata.json");
  const auto missing=f.Call({{"apiVersion",2},{"operation","resolve-default"}});
  Check(!missing.value("ok",false) && missing.at("error").at("code")=="default_missing","resolve created a Default descriptor");
  auto response=f.Call({{"apiVersion",2},{"operation","ensure-default"}});
  Check(response.value("ok",false) && response.at("apiVersion")==2,response.dump());
  const auto profile=response.at("profile");const auto id=profile.at("id").get<std::string>();
  Check(ValidId(id) && profile.at("kind")=="windows-user" && profile.at("name")=="Default"
      && profile.at("builtIn")==true && !profile.at("ownerUserId").get<std::string>().empty(),"Default lacks typed immutable user identity");
  Check(!profile.contains("preferencesInitialized") && !profile.contains("configPath") && !profile.contains("logPath"),"Default claims isolated data ownership");
  Check(profile.at("preferenceScope")=="windows-user" && profile.at("configurationScope")=="installation","Default data scopes are incorrect");
  Check(std::distance(fs::directory_iterator(f.root/"profiles"/id),fs::directory_iterator{})==1,"Default created isolated account files");
  const auto baseline=f.Call({{"apiVersion",2},{"operation","list"}});
  const auto active_finder=f.root/"profiles"/".DS_Store", archived_finder=f.root/"archives"/".DS_Store",
      descriptor_finder=f.root/"profiles"/id/".DS_Store";
  for(const auto& file:{active_finder,archived_finder,descriptor_finder}) std::ofstream(file)<<"synthetic Finder metadata";
  const auto finder_list=f.Call({{"apiVersion",2},{"operation","list"}});
  Check(finder_list.at("profiles")==baseline.at("profiles") && finder_list.at("issues").empty()
      && finder_list.at("revision")==baseline.at("revision"),"Finder metadata changed typed Default discovery or revision");
  Check(f.Call({{"apiVersion",2},{"operation","ensure-default"}}).at("profile")==profile,"ensure changed persistent Default identity");
  Check(f.Call({{"apiVersion",2},{"operation","resolve-default"}}).at("profile")==profile,"resolve disagrees with ensure");
  for(const auto& file:{active_finder,archived_finder,descriptor_finder})
    Check(fs::is_regular_file(file) && FixtureBytes(file)=="synthetic Finder metadata","Default discovery altered Finder metadata");
  for(const auto* name:{"unexpected-file",".write-interrupted"}) {
    const auto unknown=f.root/"profiles"/id/name;std::ofstream(unknown)<<"synthetic unknown metadata";
    const auto refused=f.Call({{"apiVersion",2},{"operation","resolve-default"}});
    Check(!refused.value("ok",false),"unknown Default metadata was ignored with Finder metadata");
    fs::remove(unknown);
  }
  Check(f.Call({{"operation","list"}}).at("profiles").size()==1,"older client received typed Default as isolated profile");
  const auto old_direct=f.Call({{"operation","paths"},{"id",id}});
  Check(!old_direct.value("ok",false) && old_direct.at("error").at("code")=="api_version","older client opened Default as isolated profile");
  const auto list=f.Call({{"apiVersion",2},{"operation","list"}});
  Check(list.at("profiles").size()==2 && list.at("issues").empty(),"typed discovery lost existing isolated profile");
  for (const auto& item:list.at("profiles"))
    if (item.at("id")==isolated.at("id")) Check(item.at("kind")=="isolated" && item.at("configPath")==isolated.at("configPath"),"existing isolated projection changed ownership");
  for (const auto* operation:{"archive","rename","delete","launch"}) {
    const auto denied=f.Call({{"apiVersion",2},{"operation",operation},{"id",id},{"name","Renamed"},{"expectedRevision",profile.at("revision")}});
    Check(!denied.value("ok",false) && denied.at("error").at("code")=="profile_kind",std::string("Default accepted isolated operation ")+operation);
  }
  Throws([&]{ SessionLease access(f.root,id); },"Default acquired an isolated writer lease");
  Throws([&]{ BrowserLease access(f.root,id); },"Default acquired an isolated browser/data lease");
  const auto other_launch=f.Call({{"apiVersion",2},{"operation","launch-ordinary"},{"id",isolated.at("id")}});
  Check(!other_launch.value("ok",false) && other_launch.at("error").at("code")=="profile_kind","ordinary launch bypassed isolated account routing");
  const auto missing_install=f.Call({{"apiVersion",2},{"operation","launch-ordinary"},{"id",id}});
  Check(!missing_install.value("ok",false) && missing_install.at("error").at("code")=="installation_required","ordinary launch requires no installation");
  const auto game=f.root/"synthetic-game";fs::create_directory(game);
  const auto edited=f.Call({{"apiVersion",2},{"operation","edit"},{"id",id},{"gameDirectory",game.string()},{"expectedRevision",profile.at("revision")}});
  Check(edited.value("ok",false) && edited.at("profile").at("id")==id,edited.dump());
  Check(f.Call({{"apiVersion",2},{"operation","ensure-default"}}).at("profile").at("id")==id,"installation change recreated Default");
  Check(fs::file_size(f.root/"profiles"/isolated.at("id").get<std::string>()/"metadata.json")==isolated_before,"Default changed isolated metadata");
  Check(fs::is_empty(f.root/"sessions"),"Default published isolated readiness/session state");
  const auto duplicate=std::string(32,'e');fs::create_directory(f.root/"profiles"/duplicate);
  fs::copy_file(f.root/"profiles"/id/"metadata.json",f.root/"profiles"/duplicate/"metadata.json");
  const auto conflict=f.Call({{"apiVersion",2},{"operation","ensure-default"}});
  Check(!conflict.value("ok",false) && conflict.at("error").at("code")=="duplicate_default","duplicate Default identity accepted");
  fs::remove_all(f.root/"profiles"/duplicate);
  auto metadata=Json::parse(std::ifstream(f.root/"profiles"/id/"metadata.json"));
  metadata["ownerUserId"]="S-1-5-21-0-0-0-1";
  std::ofstream(f.root/"profiles"/id/"metadata.json",std::ios::trunc)<<metadata.dump();
  const auto mismatch=f.Call({{"apiVersion",2},{"operation","ensure-default"}});
  Check(!mismatch.value("ok",false) && mismatch.at("error").at("code")=="invalid_metadata","Default owner mismatch silently replaced identity");
}
#endif
void IdentityRevisionAndConflict()
{
  Fixture f;const auto first=f.Create("Science");const auto id=first.at("id").get<std::string>();
  Check(id.size()==32 && id.find_first_not_of("0123456789abcdef")==std::string::npos,"generated ID is not immutable hex form");
  const auto duplicate=Json::parse(ExecuteCatalogRequest(
      R"({"apiVersion":1,"operation":"list","operation":"create","name":"Science"})"));
  Check(!duplicate.value("ok",false),"duplicate JSON authority properties accepted");
  const auto truncated_root=f.RootText()+std::string(1,'\0')+"/different";
  const auto malformed_root=Json::parse(ExecuteCatalogRequest(Json{{"apiVersion",1},
      {"root",truncated_root},{"operation","create"},{"name","Truncated"}}.dump()));
  Check(!malformed_root.value("ok",false),"NUL path silently selected truncated catalog root");
  Check(f.Call({{"operation","list"}}).at("profiles").size()==1,"malformed root request mutated real prefix catalog");
  const auto malformed_game=f.Call({{"operation","edit"},{"id",id},{"gameDirectory",truncated_root},
      {"expectedRevision",first.at("revision")}});
  Check(!malformed_game.value("ok",false),"NUL preferred installation silently accepted truncated path");
  const auto renamed=f.Call({{"operation","rename"},{"id",id},{"name","Engineering"},{"expectedRevision",first.at("revision")}});
  Check(renamed.value("ok",false),renamed.dump());
  Check(renamed.at("profile").at("id")==id,"rename changed immutable identity");
  const auto stale=f.Call({{"operation","rename"},{"id",id},{"name","Stale"},{"expectedRevision",first.at("revision")}});
  Check(!stale.value("ok",false),"stale metadata update overwrote newer name");
  Check(f.Find(id).at("name")=="Engineering","failed stale update altered metadata");
  const auto conflict=f.root/"archives"/id;
  fs::create_directories(conflict);
  fs::copy_file(f.root/"profiles"/id/"metadata.json",conflict/"metadata.json");
  const auto catalog=f.Call({{"operation","list"}});
  Check(!catalog.value("ok",false) || (catalog.contains("issues") && !catalog.at("issues").empty()),"duplicate active/archive identity concealed");
  const auto archived=f.Call({{"operation","archive"},{"id",id},{"expectedRevision",renamed.at("profile").at("revision")}});
  Check(!archived.value("ok",false),"archive overwrote existing identity");
}
void IncompleteEntriesAreVisibleFailures()
{
  Fixture f;f.Create("Valid");
  const auto incomplete=f.root/"profiles"/std::string(32,'1');fs::create_directory(incomplete);
  auto response=f.Call({{"operation","list"}});
  Check(!response.value("ok",false) || (response.contains("issues") && !response.at("issues").empty()),"incomplete creation silently disappeared");
  std::ofstream(incomplete/"metadata.json")<<"{invalid";
  response=f.Call({{"operation","list"}});
  Check(!response.value("ok",false) || (response.contains("issues") && !response.at("issues").empty()),"corrupt metadata silently disappeared");
}
void InterruptedCatalogRecovery()
{
  Fixture f;const auto profile=f.Create("Preserved recovery");const auto id=profile.at("id").get<std::string>();
  const auto directory=f.root/"profiles"/id;const auto original=FixtureBytes(directory/"metadata.json");
  const auto pending=".write-"+std::string(32,'a')+".tmp";
  std::ofstream(directory/pending)<<"{incomplete";
  auto inspect=[&](const std::string& entry){
    const auto result=f.Call({{"apiVersion",2},{"operation","inspect-recovery"}});Check(result.value("ok",false),result.dump());
    for(const auto& item:result.at("entries"))if(item.at("entry")==entry)return item;
    throw std::runtime_error("Recovery entry missing");
  };
  auto repair=[&](const Json& entry,const char* action,Json extra=Json::object()){
    Json request{{"apiVersion",2},{"operation","repair-catalog"},{"scope",entry.at("scope")},{"entry",entry.at("entry")},
      {"expectedRevision",entry.at("revision")},{"confirmed",true},{"action",action}};request.update(extra);return f.Call(request);
  };
  auto entry=inspect(id);Check(!entry.at("healthy").get<bool>(),"Interrupted metadata was hidden");
  const auto denied=repair(entry,"keep-current",{{"confirmed",false}});Check(!denied.value("ok",false),"Recovery skipped confirmation");
  Throws([&]{SessionLease lease(f.root,id);},"Strict launch accepted interrupted metadata");
  auto repaired=repair(entry,"keep-current");Check(repaired.value("ok",false),repaired.dump());
  Check(FixtureBytes(directory/"metadata.json")==original,"Keeping current changed metadata");
  Check(FixtureBytes(fs::u8path(repaired.at("preservedAt").get<std::string>())/pending)=="{incomplete","Interrupted bytes were not preserved");
  Check(f.Find(id).at("name")=="Preserved recovery","Profile identity changed after repair");
  // Invalid primary + complete candidate: explicitly choose the valid metadata.
  std::ofstream(directory/"metadata.json")<<"{bad primary";std::ofstream(directory/pending)<<original;
  entry=inspect(id);Check(entry.at("candidates").size()==1,"Valid pending metadata was not offered");
  const auto stale=entry;std::ofstream(directory/pending)<<original<<"\n";
  Check(!repair(stale,"restore-metadata",{{"candidate",pending}}).value("ok",false),"Stale candidate approval survived changed bytes");
  entry=inspect(id);repaired=repair(entry,"restore-metadata",{{"candidate",pending}});Check(repaired.value("ok",false),repaired.dump());
  Check(FixtureBytes(fs::u8path(repaired.at("preservedAt").get<std::string>())/"metadata.json")=="{bad primary","Damaged primary evidence lost");
  {SessionLease lease(f.root,id);
    Check(!repair(inspect(id),"quarantine").value("ok",false),"Recovery moved a live profile");}
  entry=inspect(id);repaired=repair(entry,"quarantine");Check(repaired.value("ok",false),repaired.dump());
  Check(!fs::exists(directory),"Quarantine remained in active discovery");
  auto history=f.Call({{"apiVersion",2},{"operation","inspect-recovery"}}).at("retained");Check(history.size()==1,"Quarantined profile not restorable");
  auto restored=f.Call({{"apiVersion",2},{"operation","repair-catalog"},{"action","restore-entry"},
    {"recoveryId",history.at(0).at("recoveryId")},{"expectedRevision",history.at(0).at("revision")},{"confirmed",true}});
  Check(restored.value("ok",false),restored.dump());Check(f.Find(id).at("id")==id,"Restored profile changed immutable ID");
  const auto stagedId=std::string(32,'c'),stagedName=".create-"+stagedId;
  fs::create_directory(f.root/"profiles"/stagedName);std::ofstream(f.root/"profiles"/stagedName/"metadata.json")<<original;
  repaired=repair(inspect(stagedName),"complete-creation");Check(repaired.value("ok",false),repaired.dump());
  Check(f.Find(stagedId).at("id")==stagedId,"Staged creation changed its original ID");
  f.created_ids.push_back(stagedId);
  Check(!repair(inspect(id),"quarantine",{{"entry","../escape"}}).value("ok",false),"Recovery accepted traversal selector");
  // Receipt corruption is evidence to reconcile, never permanent ownership.
  const auto receipt=f.root/"sessions"/(id+".json");std::ofstream(receipt)<<"{invalid session";
  entry=inspect(id);Check(!repair(entry,"quarantine").value("ok",false),"Corrupt receipt silently bypassed inactivity");
  auto changed=entry;std::ofstream(receipt)<<"{changed session";
  Check(!repair(changed,"retain-stale-receipts").value("ok",false),"Stale receipt approval survived changed bytes");
  repaired=repair(inspect(id),"retain-stale-receipts");Check(repaired.value("ok",false),repaired.dump());
  Check(FixtureBytes(fs::u8path(repaired.at("preservedAt").get<std::string>())/(id+".json"))=="{changed session","Damaged session receipt bytes lost");
  Check(!fs::exists(receipt),"Retained receipt still blocks admission");
  {ProfileRepairLease lease(f.root,id);Check(lease.Owns(),"Repair exclusion not admitted after receipt reconciliation");}
  // Oversized metadata keeps bounded parsing while still permitting preservation.
  const auto large=std::string(70000,'x');std::ofstream(directory/"metadata.json")<<large;
  std::ofstream(directory/pending)<<original;entry=inspect(id);
  repaired=repair(entry,"restore-metadata",{{"candidate",pending}});Check(repaired.value("ok",false),repaired.dump());
  Check(FixtureBytes(fs::u8path(repaired.at("preservedAt").get<std::string>())/"metadata.json")==large,"Oversized primary was discarded");
  std::ofstream(f.root/"profiles"/"unexpected.txt")<<large;
  repaired=repair(inspect("unexpected.txt"),"quarantine");Check(repaired.value("ok",false),repaired.dump());
  Check(FixtureBytes(fs::u8path(repaired.at("preservedAt").get<std::string>())/"entry")==large,"Unexpected file could not be retained");
  for(const auto& fileName:std::vector<std::string>{std::string(32,'e'),".create-"+std::string(32,'f')}) {
    std::ofstream(f.root/"profiles"/fileName)<<"opaque profile-shaped file";
    repaired=repair(inspect(fileName),"quarantine");Check(repaired.value("ok",false),repaired.dump());
    Check(FixtureBytes(fs::u8path(repaired.at("preservedAt").get<std::string>())/"entry")=="opaque profile-shaped file","Profile-shaped ordinary file was not preserved");
  }
  const auto importedId=std::string(32,'d'),importedName=".import-"+importedId;const auto imported=f.root/"profiles"/importedName;
  fs::create_directory(imported);auto importedMetadata=Json::parse(original);importedMetadata["preferencesInitialized"]=true;
  ProfilePrefsStore::CreateImported(imported,importedId,{{u"synthetic",4,{1,0,0,0}}});
  std::ofstream(imported/"metadata.json")<<importedMetadata.dump();
  repaired=repair(inspect(importedName),"complete-creation");Check(repaired.value("ok",false),repaired.dump());
  Check(f.Find(importedId).at("preferencesInitialized").get<bool>(),"Completed import reset initialization");f.created_ids.push_back(importedId);
}
#if __APPLE__
void LauncherKeepsSavedGamePath()
{
  Fixture f;
  const auto app = fs::canonical(f.root) / "Chosen.app", other = app.parent_path() / "Other.app";
  const auto game = app / "Contents/MacOS";
  fs::create_directories(game);
  const auto created = f.Call({{"operation", "create"}, {"name", "Test"}, {"gameDirectory", game.string()}});
  Check(created.value("ok", false), created.dump());
  const auto& profile = created.at("profile");
  f.created_ids.push_back(profile.at("id").get<std::string>());
  fs::rename(app, other);
  fs::create_directory_symlink(other, app);
  const auto state = f.Call({{"apiVersion", 2}, {"operation", "launcher-state"}});
  Check(state.value("ok", false) && state.at("profiles").size() == 1, state.dump());
  const auto& row = state.at("profiles").at(0);
  Check(row.at("gameDirectory") == game.string() && row.at("revision") == profile.at("revision"),
        "launcher-state followed the replacement symlink instead of returning the saved app path");
}
#endif
void FinderMetadataPreservesCatalogIdentity()
{
  Fixture f;const auto profile=f.Create("Synthetic profile");const auto id=profile.at("id").get<std::string>();
  const auto baseline=f.Call({{"operation","list"}});
  const auto active_finder=f.root/"profiles"/".DS_Store", archived_finder=f.root/"archives"/".DS_Store",
      profile_finder=f.root/"profiles"/id/".DS_Store";
  for(const auto& file:{active_finder,archived_finder,profile_finder}) std::ofstream(file)<<"synthetic Finder metadata";
  const auto listed=f.Call({{"operation","list"}});
  Check(listed.value("ok",false) && listed.at("profiles")==baseline.at("profiles") && listed.at("issues").empty()
      && listed.at("revision")==baseline.at("revision"),"plain Finder metadata changed profile identity or catalog revision");
  const auto archived=f.Mutate("archive",id);Check(archived.value("ok",false),archived.dump());
  const auto archived_list=f.Call({{"operation","list"},{"archived",true}});
  Check(archived_list.value("ok",false) && archived_list.at("profiles").size()==1 && archived_list.at("issues").empty()
      && archived_list.at("profiles").front().at("id")==id
      && archived_list.at("profiles").front().at("name")==profile.at("name"),"Finder metadata blocked archive discovery");
  std::ofstream(archived_finder,std::ios::trunc)<<"synthetic changed Finder metadata";
  const auto refreshed_archive=f.Call({{"operation","list"},{"archived",true}});
  Check(refreshed_archive.at("profiles")==archived_list.at("profiles")
      && refreshed_archive.at("revision")==archived_list.at("revision"),"Finder metadata contents changed archive revision");
  const auto restored=f.Mutate("restore",id,true);
  Check(restored.value("ok",false) && restored.at("profile")==profile,"Finder metadata changed profile identity during archive/restore");
  Check(FixtureBytes(active_finder)=="synthetic Finder metadata" && FixtureBytes(profile_finder)=="synthetic Finder metadata"
      && FixtureBytes(archived_finder)=="synthetic changed Finder metadata","catalog operations changed Finder metadata");
}
void FinderMetadataDoesNotHideUnknownEntries()
{
  Fixture f;const auto profile=f.Create("Valid");
  const auto ordinary=f.root/"profiles"/"notes.txt";std::ofstream(ordinary)<<"synthetic unknown file";
  const auto invalid=f.root/"profiles"/"invalid-profile", staged=f.root/"profiles"/".create-interrupted",
      finder=f.root/"profiles"/".DS_Store";
  for(const auto& path:{invalid,staged,finder}) fs::create_directory(path);
  const auto listed=f.Call({{"operation","list"}});
  Check(listed.value("ok",false) && listed.at("profiles").size()==1
      && listed.at("profiles").front()==profile,"unknown entries displaced the valid profile");
  for(const auto& path:{ordinary,invalid,staged,finder}) {
    bool reported=false;
    for(const auto& issue:listed.at("issues")) reported|=issue.at("id")==path.filename().string();
    Check(reported && fs::exists(path),"unknown file, malformed directory or interrupted creation was concealed");
  }
  fs::remove(finder);
  const auto target=f.root/"synthetic-link-target";std::ofstream(target)<<"synthetic Finder target";
  std::error_code error;fs::create_symlink(target,finder,error);
  if(!error) {
    const auto linked=f.Call({{"operation","list"}});bool reported=false;
    for(const auto& issue:linked.at("issues")) reported|=issue.at("id")==".DS_Store";
    Check(reported && fs::is_symlink(fs::symlink_status(finder)),"linked Finder metadata was silently ignored or changed");
  } else std::cout<<"Finder symlink fixture unavailable: "<<error.message()<<'\n';
}
void LifecycleRequiresBothWriterAndBrowserInactivity()
{
  Fixture f;const auto profile=f.Create("Lifecycle");const auto id=profile.at("id").get<std::string>();
  {
    BrowserLease browser(f.root,id);
    BrowserLease shared_browser(f.root,id);
    const auto denied=f.Mutate("archive",id);
    Check(!denied.value("ok",false),"archive moved profile with live isolated browser");
  }
  {
    SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    Check(lease.DisplayName()=="Lifecycle","session label was not captured from validated profile metadata");
    store.SetInt(u"synthetic-account",22);lease.MarkReady();
    const auto denied=f.Mutate("archive",id);
    Check(!denied.value("ok",false),"archive moved profile with live preference writer");
  }
  auto archive=f.Mutate("archive",id);Check(archive.value("ok",false),archive.dump());
  Check(f.Find(id,true).at("id")==id,"archive replaced profile identity");
  Throws([&]{SessionLease archived(f.root,id);},"archived profile admitted game session");
  auto restore=f.Mutate("restore",id,true);Check(restore.value("ok",false),restore.dump());
  {
    SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::Existing,lease);
    Check(store.GetInt(u"synthetic-account",0)==22,"archive/restore lost ID-bound account preferences");
  }
  archive=f.Mutate("archive",id);Check(archive.value("ok",false),archive.dump());
  const auto removed=f.Mutate("delete",id,true);Check(removed.value("ok",false),removed.dump());
  Check(!fs::exists(f.root/"archives"/id),"permanent deletion retained archived profile directory");
}
#if _WIN32
std::wstring Quote(std::wstring_view text)
{
  std::wstring result=L"\"";std::size_t slashes=0;
  for (auto ch:text) { if (ch==L'\\') { ++slashes;continue; } result.append(ch==L'\"'?slashes*2+1:slashes,L'\\');slashes=0;result+=ch; }
  result.append(slashes*2,L'\\');result+=L'\"';return result;
}
#endif
struct Child {
#if _WIN32
  HANDLE process=nullptr;
#else
  pid_t process=0;
#endif
  Child(const fs::path& root,const std::string& id) {
#if _WIN32
    wchar_t executable[32768]{};Check(GetModuleFileNameW(nullptr,executable,32768)>0,"test executable path unavailable");
    auto command=Quote(executable)+L" --hold-lease "+Quote(root.wstring())+L" "+Quote(std::wstring(id.begin(),id.end()));
    STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION created{};
    Check(CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&created)!=0,"could not spawn synthetic lease holder");
    process=created.hProcess;CloseHandle(created.hThread);
#else
    std::vector<char> executable(32768);auto size=static_cast<std::uint32_t>(executable.size());
    Check(_NSGetExecutablePath(executable.data(),&size)==0,"test executable path unavailable");
    auto path=root.string(),id_copy=id;
    char* args[]{executable.data(),const_cast<char*>("--hold-lease"),path.data(),id_copy.data(),nullptr};
    Check(posix_spawn(&process,executable.data(),nullptr,nullptr,args,environ)==0,"could not spawn synthetic lease holder");
#endif
  }
  ~Child() {
#if _WIN32
    if (process) { if (WaitForSingleObject(process,0)==WAIT_TIMEOUT) TerminateProcess(process,190);WaitForSingleObject(process,5000);CloseHandle(process); }
#else
    if (process) { kill(process,SIGTERM);int status=0;waitpid(process,&status,0); }
#endif
  }
  void Finish() {
#if _WIN32
    Check(WaitForSingleObject(process,5000)==WAIT_OBJECT_0,"synthetic child did not finish");DWORD code=190;
    Check(GetExitCodeProcess(process,&code) && code==0,"synthetic child failed");CloseHandle(process);process=nullptr;
#else
    int status=0;Check(waitpid(process,&status,0)==process && WIFEXITED(status) && WEXITSTATUS(status)==0,"synthetic child failed");process=0;
#endif
  }
};
void CrossProcessExclusionAndIdentity()
{
  Fixture f;const auto id=f.Create("Cross Process").at("id").get<std::string>();
  Child child(f.root,id);
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (!fs::exists(f.root/"child-ready") && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  Check(fs::exists(f.root/"child-ready"),"child lease readiness not observed");
  Throws([&]{SessionLease duplicate(f.root,id);},"another process acquired duplicate profile writer");
  const auto sessions=f.Call({{"operation","sessions"}});
  Check(sessions.value("ok",false) && !sessions.at("sessions").empty(),"live child session identity not discovered");
  const auto receipt=sessions.at("sessions").front();
  Check(receipt.at("id")==id && receipt.at("processId").get<std::uint32_t>()>0
        && !receipt.at("started").get<std::string>().empty()
        && !receipt.at("executable").get<std::string>().empty()
        && receipt.at("readiness")=="ready","session omitted verified process identity or readiness");
  auto wrong_identity=receipt;wrong_identity["started"]="not-the-current-process-start";
  std::ofstream(f.root/"sessions"/(id+".json"),std::ios::trunc)<<wrong_identity.dump();
  const auto reused=f.Call({{"operation","sessions"}});
  Check(reused.value("ok",false) && reused.at("sessions").empty(),"same PID with different process start was accepted");
  auto wrapped_pid=receipt;wrapped_pid["processId"]=receipt.at("processId").get<std::uint64_t>()+(1ull<<32);
  wrapped_pid["phase"]="pending";
  std::ofstream(f.root/"sessions"/(id+".json"),std::ios::trunc)<<wrapped_pid.dump();
  const auto malformed_pid=f.Call({{"operation","sessions"}});
  Check(malformed_pid.value("ok",false) && malformed_pid.at("sessions").empty()
      && !malformed_pid.at("issues").empty(),"oversized session PID wrapped into live admission authority");
  auto wrong_phase=receipt;wrong_phase["phase"]="unrecognized";
  std::ofstream(f.root/"sessions"/(id+".json"),std::ios::trunc)<<wrong_phase.dump();
  const auto malformed_phase=f.Call({{"operation","sessions"}});
  Check(malformed_phase.value("ok",false) && malformed_phase.at("sessions").empty()
      && !malformed_phase.at("issues").empty(),"unknown session phase accepted as authority");
  std::ofstream(f.root/"sessions"/(id+".json"),std::ios::trunc)<<receipt.dump();
  const auto denied=f.Mutate("archive",id);Check(!denied.value("ok",false),"archive moved another process's live profile");
  std::ofstream(f.root/"child-release")<<"release";child.Finish();
  const auto stopped=f.Call({{"operation","sessions"}});
  Check(stopped.value("ok",false) && stopped.at("sessions").empty(),"stale PID accepted as live session ownership");
  SessionLease now_available(f.root,id);Check(now_available.Owns(),"stopped child left permanent writer exclusion");
}
int HoldLease(const fs::path& root,const std::string& id)
{
  SessionLease lease(root,id);ProfilePrefsStore store(root,id,ProfileOpenMode::New,lease);store.FinishNewProfile();lease.MarkReady();
  std::ofstream(root/"child-ready")<<"ready";
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
  while (!fs::exists(root/"child-release") && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return fs::exists(root/"child-release")?0:190;
}
} // namespace
int main(int argc,char** argv)
{
  try {
#if _WIN32
    wchar_t test_executable[32768]{};
    Check(GetModuleFileNameW(nullptr,test_executable,32768)>0,"synthetic process path unavailable");
    if (fs::path(test_executable).filename()==L"prime.exe") {
      const auto directory=fs::path(test_executable).parent_path();
      const auto command=std::wstring(GetCommandLineW());
      const auto count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,command.data(),static_cast<int>(command.size()),nullptr,0,nullptr,nullptr);
      Check(count>0,"synthetic command line conversion failed");std::string text(count,'\0');
      Check(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,command.data(),static_cast<int>(command.size()),text.data(),count,nullptr,nullptr)==count,"synthetic command line unavailable");
      std::ofstream(directory/("arguments-"+std::to_string(GetCurrentProcessId())+".txt"))<<text;
      const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(12);
      while (!fs::exists(directory/"ordinary-release") && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(std::chrono::milliseconds(10));
      return fs::exists(directory/"ordinary-release")?0:190;
    }
#endif
    if (argc==4 && std::string_view(argv[1])=="--hold-lease") return HoldLease(fs::u8path(argv[2]),argv[3]);
    ProcessActivityArguments();LauncherStateAndSelection();CatalogLocationIsReadOnly();ProcessDiagnosticsRetainTheOriginalObservation();LabelsAreExplicitAndAdvisory();
    BrowserChoicesAreExplicitAndClosed();BrowserCatalogOptionsFailBeforeStorage();
#if _WIN32
    DefaultIsTypedMetadataOnly();NativeApiProjectsTypedDefault();InstallationRegistrationsBindPhysicalDirectories();OrdinaryLaunchDoesNotRequestIsolation();
#elif __APPLE__
    LauncherKeepsSavedGamePath();
#endif
    IdentityRevisionAndConflict();IncompleteEntriesAreVisibleFailures();InterruptedCatalogRecovery();FinderMetadataPreservesCatalogIdentity();
    FinderMetadataDoesNotHideUnknownEntries();LifecycleRequiresBothWriterAndBrowserInactivity();CrossProcessExclusionAndIdentity();
    std::cout<<"profile catalog tests passed\n";return 0;
  } catch (const std::exception& error) { std::cerr<<"profile catalog tests failed: "<<error.what()<<'\n';return 1; }
}
