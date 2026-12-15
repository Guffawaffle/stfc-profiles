#include "stfc_profiles/catalog.h"
#include "stfc_profiles/browser_launch.h"
#include "stfc_profiles/session.h"
#include "stfc_profiles/user_import.h"
#include "stfc_profiles/macos_browser_policy.h"
#include "../src/catalog_error.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#if _WIN32
#include <Windows.h>
#include <shobjidl.h>
#include <commctrl.h>
#else
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif
using Json=nlohmann::json;
namespace {
std::filesystem::path Path(std::string_view value)
{ return std::filesystem::u8path(value.begin(),value.end()); }
std::string Utf8Path(const std::filesystem::path& path)
{ const auto value=path.u8string(); return {value.begin(),value.end()}; }

struct Arguments {
  std::string operation;
  std::map<std::string,std::string> values;
  std::vector<std::string> positional;
  bool json=false,archived=false,permanent=false,approve_elevation=false,confirm=false,all_games=false;
};
Arguments Parse(const std::vector<std::string>& input)
{
  Arguments result;
  for (std::size_t i=1;i<input.size();++i) {
    const auto& argument=input[i];
    if (argument=="--approve-elevation") { result.approve_elevation=true; continue; }
    if (argument=="--json") { result.json=true; continue; }
    if (argument=="--confirm") { result.confirm=true; continue; }
    if (argument=="--archived") { result.archived=true; continue; }
    if (argument=="--permanent") { result.permanent=true; continue; }
#if __APPLE__
    if (argument=="--all-games") {
      if (result.all_games) throw std::runtime_error("--all-games was specified more than once");
      result.all_games=true;
      continue;
    }
#endif
    if (argument=="--profile" || argument=="--game" || argument=="--game-dir" || argument=="--root"
        || argument=="--output" || argument=="--expected-revision" || argument=="--expected-version"
        || argument=="--url" || argument=="--ready-fd" || argument=="--user" || argument=="--installation" || argument=="--runtime"
        || argument=="--browser" || argument=="--browser-mode" || argument=="--scope" || argument=="--entry"
        || argument=="--action" || argument=="--candidate" || argument=="--recovery-id") {
      if (i+1==input.size() || input[i+1].starts_with("--"))
        throw std::runtime_error(argument+" requires a separate value");
      if (!result.values.emplace(argument=="--game-dir"?"--game":argument,input[++i]).second)
        throw std::runtime_error(argument+" was specified more than once");
      continue;
    }
    if (argument.starts_with("--") && argument!="--help" && argument!="--internal-browser"
        && argument!="--internal-user-import")
      throw std::runtime_error("unknown option: "+argument);
    if (result.operation.empty()) result.operation=argument;
    else result.positional.push_back(argument);
  }
  return result;
}
std::string Required(const Arguments& args,const char* key)
{
  const auto value=args.values.find(key);
  if (value==args.values.end() || value->second.empty()) throw std::runtime_error(std::string(key)+" is required");
  return value->second;
}
Json Call(Json request)
{
  request["apiVersion"]=2;
  return Json::parse(stfc::profiles::ExecuteCatalogRequest(request.dump()));
}
Json Failure(std::string_view code,std::string_view message)
{ return {{"apiVersion",2},{"ok",false},{"error",{{"code",code},{"message",message}}}}; }
#if _WIN32
std::wstring ImportWide(std::string_view text) {
  const auto length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0);
  if (!length) throw std::runtime_error("The import explanation could not be displayed.");
  std::wstring output(length,L'\0');
  MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),output.data(),length);
  return output;
}
bool ConfirmUserDiscovery() {
  TASKDIALOG_BUTTON buttons[]{{IDOK,L"&Continue"},{IDCANCEL,L"&Not now"}};
  TASKDIALOGCONFIG dialog{sizeof(dialog)};
  dialog.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
  dialog.pszWindowTitle=L"STFC Profiles"; dialog.pszMainIcon=TD_INFORMATION_ICON;
  dialog.pszMainInstruction=L"Find other Windows users with STFC data";
  dialog.pszContent=L"We'll check which Windows users have saved STFC data. This step only lists users; it won't copy a login or create a profile.\n\nWindows needs permission to check protected user setups. Choose Continue to open the Windows permission prompt. If needed, Windows will ask for an administrator's username and password.";
  dialog.cButtons=2; dialog.pButtons=buttons; dialog.nDefaultButton=IDCANCEL;
  dialog.pszExpandedInformation=L"Only user names, identifiers and STFC data availability are returned. Saved logins are copied only after you select a user and review an import. Profiles does not ask for or store Windows passwords.";
  dialog.pszExpandedControlText=L"Why is this needed?";
  int selected=IDCANCEL;
  if (FAILED(TaskDialogIndirect(&dialog,&selected,nullptr,nullptr)))
    throw std::runtime_error("The discovery explanation could not open. No permission request was made.");
  return selected==IDOK;
}
bool ConfirmImportElevation(const Json& plan) {
  const auto title=ImportWide("Import "+plan.at("sourceUserName").get<std::string>()+"'s STFC setup");
  const auto content=ImportWide("We'll copy the saved STFC login and game settings into "+plan.at("name").get<std::string>()
      +", a new profile for Windows user "+plan.at("destinationUserName").get<std::string>()
      +". The original setup will stay as it is.\n\n"+plan.at("reason").get<std::string>()
      +" Choose Continue to open the Windows permission prompt. If needed, Windows will ask for an administrator's username and password.");
  TASKDIALOG_BUTTON buttons[]{{IDOK,L"&Continue"},{IDCANCEL,L"&Not now"}};
  TASKDIALOGCONFIG dialog{sizeof(dialog)};
  dialog.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
  dialog.pszWindowTitle=L"STFC Profiles"; dialog.pszMainIcon=TD_INFORMATION_ICON;
  dialog.pszMainInstruction=title.c_str(); dialog.pszContent=content.c_str();
  dialog.cButtons=2; dialog.pButtons=buttons; dialog.nDefaultButton=IDCANCEL;
  dialog.pszExpandedInformation=L"The helper reads only the selected user's STFC preferences. The new profile is saved for your current Windows user. Profiles never asks for or stores a Windows password.";
  dialog.pszExpandedControlText=L"Why is this needed?";
  int selected=IDCANCEL;
  if (FAILED(TaskDialogIndirect(&dialog,&selected,nullptr,nullptr)))
    throw std::runtime_error("The import explanation could not open. No permission request was made.");
  return selected==IDOK;
}
#endif
void Help()
{
  std::cout<<"stfc-profiles default [--json]\n"
           <<"stfc-profiles resolve-default [--json]\n"
           <<"  Default is the existing Windows setup; --profile default resolves its immutable ID.\n"
           <<"stfc-profiles list [--archived]\n"
           <<"stfc-profiles installations [--json]\n"
           <<"stfc-profiles register-installation NAME --game PATH\n"
           <<"stfc-profiles installation-paths --installation ID\n"
           <<"stfc-profiles create NAME [--game PATH | --installation ID]\n"
           <<"stfc-profiles users [--json] [--approve-elevation]\n"
           <<"stfc-profiles import NAME --user SID [--game PATH] [--approve-elevation]\n"
           <<"  Imports saved login and game preferences by Windows user, preserving the source.\n"
           <<"  --approve-elevation shows the explanation, then opens native Windows approval if needed.\n"
           <<"stfc-profiles rename --profile ID NAME\n"
           <<"stfc-profiles edit --profile ID [--game PATH]\n"
           <<"stfc-profiles label --profile ID [--expected-revision REVISION] [--archived]\n"
           <<"stfc-profiles launch --profile ID [--game PATH]\n"
#if __APPLE__
           <<"stfc-profiles launcher-state [--game PATH | --all-games] [--json]\n"
           <<"stfc-profiles launcher-launch --profile ID --game PATH --runtime DYLIB [--expected-revision REVISION]\n"
#endif
           <<"  macOS: --game is the app's Contents/MacOS directory; --runtime is the bundled dylib.\n"
           <<"  macOS sign-in: --browser chrome|edge [--browser-mode isolated|incognito-test].\n"
           <<"  incognito-test uses the usual shared private browser session; isolation is not claimed.\n"
           <<"stfc-profiles sessions\n"
           <<"stfc-profiles location\n"
           <<"stfc-profiles archive --profile ID\n"
           <<"stfc-profiles restore --profile ID\n"
           <<"stfc-profiles delete --profile ID --archived --permanent\n"
           <<"stfc-profiles shortcut --profile ID --output PATH [--game PATH]\n"
           <<"stfc-profiles game status [--game PATH | --profile ID]\n"
           <<"stfc-profiles game check [--game PATH | --profile ID]\n"
           <<"stfc-profiles game update [--game PATH | --profile ID] [--expected-version VERSION]\n"
           <<"stfc-profiles game recover [--game PATH | --profile ID]\n"
           <<"stfc-profiles recovery inspect [--json]\n"
           <<"stfc-profiles recovery repair --scope profiles|archives --entry NAME --action ACTION --expected-revision REVISION --confirm\n"
           <<"  Actions: keep-current, restore-metadata (--candidate FILE), complete-creation, quarantine, retain-stale-receipts.\n"
           <<"stfc-profiles recovery restore --recovery-id ID --expected-revision REVISION --confirm\n"
           <<"stfc-profiles recovery preferences --profile ID\n"
           <<"stfc-profiles recovery restore-preferences --profile ID --expected-revision REVISION --confirm\n"
           <<"Options: --json, --root PATH, --expected-revision REVISION\n";
}
#if _WIN32
std::wstring Wide(std::string_view value)
{
  const auto count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),nullptr,0);
  if (count<=0) throw std::runtime_error("invalid UTF-8 argument");
  std::wstring result(count,L'\0');
  if (!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),static_cast<int>(value.size()),result.data(),count))
    throw std::runtime_error("could not convert UTF-8 argument");
  return result;
}
std::wstring Quote(std::wstring_view value)
{
  std::wstring result=L"\"";
  std::size_t slashes=0;
  for (const auto ch:value) {
    if (ch==L'\\') { ++slashes; continue; }
    result.append(ch==L'\"'?slashes*2+1:slashes,L'\\'); slashes=0; result+=ch;
  }
  result.append(slashes*2,L'\\'); result+=L'\"'; return result;
}
Json Shortcut(const Arguments& args,const Json& profile)
{
  const auto output=std::filesystem::absolute(Path(Required(args,"--output"))).lexically_normal();
  if (output.extension()!=L".lnk") throw std::runtime_error("shortcut output must end with .lnk");
  if (std::filesystem::exists(output)) throw std::runtime_error("shortcut output already exists");
  const auto init=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
  if (FAILED(init)) throw std::runtime_error("could not initialize native shortcut creation");
  struct Uninit { ~Uninit(){ CoUninitialize(); } } uninit;
  IShellLinkW* link=nullptr;
  if (FAILED(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,IID_IShellLinkW,reinterpret_cast<void**>(&link))))
    throw std::runtime_error("could not create native shortcut");
  struct Release { IShellLinkW* link; ~Release(){ link->Release(); } } release{link};
  std::vector<wchar_t> executable_path(32768);
  const auto length=GetModuleFileNameW(nullptr,executable_path.data(),static_cast<DWORD>(executable_path.size()));
  if (!length || length==executable_path.size()) throw std::runtime_error("could not resolve the running profile coordinator");
  const auto target=std::filesystem::path(std::wstring(executable_path.data(),length));
  std::wstring arguments=L"launch --profile "+Quote(Wide(profile.at("id").get<std::string>()));
  if (args.values.contains("--installation")) arguments+=L" --installation "+Quote(Wide(args.values.at("--installation")));
  if (args.values.contains("--game")) arguments+=L" --game "+Quote(Wide(args.values.at("--game")));
  if (args.values.contains("--root")) arguments+=L" --root "+Quote(Wide(args.values.at("--root")));
  if (FAILED(link->SetPath(target.c_str())) || FAILED(link->SetArguments(arguments.c_str()))
      || FAILED(link->SetWorkingDirectory(target.parent_path().c_str()))
      || FAILED(link->SetDescription(Wide("STFC profile: "+profile.at("name").get<std::string>()).c_str())))
    throw std::runtime_error("could not configure native shortcut");
  IPersistFile* file=nullptr;
  if (FAILED(link->QueryInterface(IID_IPersistFile,reinterpret_cast<void**>(&file))))
    throw std::runtime_error("native shortcut persistence is unavailable");
  GUID guid{};wchar_t suffix[40]{};
  if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,suffix,40)) {
    file->Release();throw std::runtime_error("could not allocate native shortcut staging path");
  }
  auto temporary=output;temporary+=L"."+std::wstring(suffix)+L".tmp.lnk";
  struct Stage { std::filesystem::path path;~Stage(){DeleteFileW(path.c_str());} } stage{temporary};
  const auto saved=file->Save(temporary.c_str(),TRUE);
  file->Release();
  if (FAILED(saved)) throw std::runtime_error("could not save native shortcut");
  HANDLE handle=CreateFileW(temporary.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
  if (handle==INVALID_HANDLE_VALUE) throw std::runtime_error("could not flush native shortcut");
  const bool flushed=FlushFileBuffers(handle)!=0;
  const bool closed=CloseHandle(handle)!=0;
  if (!flushed || !closed || !MoveFileExW(temporary.c_str(),output.c_str(),MOVEFILE_WRITE_THROUGH))
    throw std::runtime_error("could not publish native shortcut without overwriting another file");
  return {{"apiVersion",2},{"ok",true},{"profile",profile},{"shortcut",Utf8Path(output)}};
}
#else
int InternalBrowser(const Arguments& args)
{
  if (!args.positional.empty() || args.json || args.archived || args.permanent || args.approve_elevation)
    throw std::runtime_error("invalid browser guardian arguments");
  for (const auto& [key,value]:args.values)
    if (key!="--root" && key!="--profile" && key!="--url" && key!="--ready-fd"
        && key!="--browser" && key!="--browser-mode")
      throw std::runtime_error("invalid browser guardian option");
  const auto root=args.values.contains("--root") ? Path(args.values.at("--root")) : stfc::profiles::DefaultCatalogRoot();
  const auto id=Required(args,"--profile"),url=Required(args,"--url");
  if (id.size()!=32 || id.find_first_not_of("0123456789abcdef")!=std::string::npos)
    throw std::runtime_error("invalid browser profile ID");
  if (!stfc::profiles::IsSafeBrowserUrl(std::string_view(url)))
    throw std::runtime_error("invalid isolated browser URL");
  const auto option=[&](const char* name)->std::optional<std::string_view> {
    const auto item=args.values.find(name);
    return item==args.values.end() ? std::nullopt : std::optional<std::string_view>(item->second);
  };
  const auto requested=stfc::profiles::ParseBrowserLaunchOptions(option("--browser"),option("--browser-mode"));
  const auto descriptor=Required(args,"--ready-fd");
  std::size_t used=0;
  const int ready_fd=std::stoi(descriptor,&used);
  if (used!=descriptor.size() || ready_fd<3 || fcntl(ready_fd,F_GETFD)==-1)
    throw std::runtime_error("invalid browser readiness descriptor");
  fcntl(ready_fd,F_SETFD,FD_CLOEXEC);
  if (requested && requested->mode==stfc::profiles::BrowserMode::kIncognitoTest) {
    if (!std::filesystem::is_regular_file(Path(stfc::profiles::BrowserExecutablePath(requested->app))))
      throw std::runtime_error("The selected browser is not installed in Applications.");
    if (!stfc::profiles::MacBrowserAllowsPrivateWindow(
        stfc::profiles::BrowserPreferenceDomain(requested->app),requested->app))
      throw std::runtime_error("The selected browser's private-browsing policy does not allow this experiment or could not be read.");
    auto parts=stfc::profiles::BuildMacBrowserCommand(*requested,{},url);
    std::vector<char*> argv; for (auto& value:parts) argv.push_back(value.data()); argv.push_back(nullptr);
    pid_t opener=0;
    if (posix_spawn(&opener,parts.front().c_str(),nullptr,nullptr,argv.data(),environ)!=0)
      throw std::runtime_error("could not request the private browser window");
    int result=0;
    while (waitpid(opener,&result,0)<0) if (errno!=EINTR) throw std::runtime_error("could not observe the browser opener");
    if (!WIFEXITED(result) || WEXITSTATUS(result)!=0)
      throw std::runtime_error("macOS did not accept the private browser request");
    // This acknowledges only LaunchServices acceptance. The ordinary browser
    // can reuse its existing private session; we own no browser/data lease or
    // process group, and must never terminate or claim isolation of that tree.
    const char ready='R';
    if (write(ready_fd,&ready,1)!=1) throw std::runtime_error("browser opener acknowledgment failed");
    close(ready_fd);
    return 0;
  }
  stfc::profiles::BrowserLease lease(root,id);
  auto data=lease.Directory()/(requested ? stfc::profiles::BrowserDataDirectoryName(requested->app) : "browser");
  if (std::filesystem::is_symlink(std::filesystem::symlink_status(data)))
    throw std::runtime_error("isolated browser directory is redirected");
  std::filesystem::create_directory(data);
  std::filesystem::path browser;
  for (const auto app:{stfc::profiles::BrowserApp::kEdge,stfc::profiles::BrowserApp::kChrome}) {
    if (requested && requested->app!=app) continue;
    const auto candidate=Path(stfc::profiles::BrowserExecutablePath(app));
    if (std::filesystem::is_regular_file(candidate)
        && stfc::profiles::MacBrowserAllowsPrivateStore(stfc::profiles::BrowserPreferenceDomain(app))) {
      browser=std::filesystem::canonical(candidate); break;
    }
  }
  if (browser.empty()) throw std::runtime_error(requested
      ? "The selected browser must be installed in Applications without a UserDataDir policy override."
      : "Chrome or Edge without a UserDataDir policy override is required for isolated sign-in");
  std::vector<std::string> parts=requested
      ? stfc::profiles::BuildMacBrowserCommand(*requested,lease.Directory(),url)
      : std::vector<std::string>{browser.string(),"--user-data-dir="+data.string(),"--no-first-run",
                                "--disable-background-mode","--new-window",url};
  std::vector<char*> argv; for (auto& value:parts) argv.push_back(value.data()); argv.push_back(nullptr);
  posix_spawnattr_t attributes;
  if (posix_spawnattr_init(&attributes)!=0) throw std::runtime_error("could not initialize browser spawn");
  if (posix_spawnattr_setflags(&attributes,POSIX_SPAWN_SETPGROUP|POSIX_SPAWN_START_SUSPENDED)!=0
      || posix_spawnattr_setpgroup(&attributes,0)!=0) {
    posix_spawnattr_destroy(&attributes);
    throw std::runtime_error("could not prepare browser group admission");
  }
  pid_t pid=0;
  const auto status=posix_spawn(&pid,browser.c_str(),nullptr,&attributes,argv.data(),environ);
  posix_spawnattr_destroy(&attributes);
  if (status!=0) throw std::runtime_error("could not start isolated browser");
  try {
    lease.MarkBrowserStarted(static_cast<std::uint32_t>(pid));
    if (kill(pid,SIGCONT)!=0) throw std::runtime_error("could not resume isolated browser");
  } catch (...) { kill(-pid,SIGKILL);waitpid(pid,nullptr,0);throw; }
  const char ready='R';
  if (write(ready_fd,&ready,1)!=1) { kill(-pid,SIGTERM); throw std::runtime_error("browser readiness handoff failed"); }
  close(ready_fd);
  int result=0;
  while (waitpid(pid,&result,0)<0) if (errno!=EINTR) throw std::runtime_error("could not observe isolated browser");
  while (kill(-pid,0)==0 || errno==EPERM) sleep(1);
  return WIFEXITED(result) ? WEXITSTATUS(result) : 190;
}
#endif

int Run(const std::vector<std::string>& input)
{
  const bool json_output=std::find(input.begin(),input.end(),"--json")!=input.end();
  try {
    auto args=Parse(input);
    if (args.all_games && (args.operation!="launcher-state" || args.values.contains("--game") || args.values.contains("--installation")))
      throw std::runtime_error("--all-games applies only to launcher-state without an installation selector");
    if (args.operation.empty() || args.operation=="--help" || args.operation=="help") { Help(); return 0; }
    if (args.operation=="recovery") {
      if (args.positional.size()!=1 || args.archived || args.permanent || args.approve_elevation)
        throw std::runtime_error("Use recovery inspect|repair|restore|preferences|restore-preferences with explicit selectors.");
      const std::map<std::string,std::string> operations{{"inspect","inspect-recovery"},{"repair","repair-catalog"},
        {"restore","repair-catalog"},{"preferences","inspect-preferences"},{"restore-preferences","restore-preferences"}};
      const auto verb=args.positional.front(); const auto selected=operations.find(verb);
      if(selected==operations.end())throw std::runtime_error("Unknown recovery command.");
      Json request{{"operation",selected->second},{"confirmed",args.confirm}};
      for(const auto& [option,value]:args.values){
        const std::map<std::string,std::string> fields{{"--root","root"},{"--scope","scope"},{"--entry","entry"},
          {"--action","action"},{"--candidate","candidate"},{"--recovery-id","recoveryId"},
          {"--expected-revision","expectedRevision"},{"--profile","id"}};
        const auto field=fields.find(option);if(field==fields.end())throw std::runtime_error(option+" is not a recovery option");
        request[field->second]=value;
      }
      if(verb=="restore")request["action"]="restore-entry";
      if(verb=="repair"||verb=="restore"||verb=="restore-preferences") {
        Required(args,"--expected-revision");
        if(!args.confirm)throw std::runtime_error("Inspect the selected data, then repeat with --confirm to preserve and repair it.");
      }
      if(verb=="repair"){Required(args,"--scope");Required(args,"--entry");Required(args,"--action");}
      if(verb=="restore")Required(args,"--recovery-id");
      if(verb=="preferences"||verb=="restore-preferences")Required(args,"--profile");
      const auto response=Call(request);std::cout<<response.dump(args.json?-1:2)<<'\n';return response.value("ok",false)?0:1;
    }
    if(args.confirm || args.values.contains("--scope") || args.values.contains("--entry")
        || args.values.contains("--action") || args.values.contains("--candidate") || args.values.contains("--recovery-id"))
      throw std::runtime_error("Recovery selectors and --confirm apply only to recovery commands.");
#if ! _WIN32
    if (args.operation=="--internal-browser") return InternalBrowser(args);
#endif
    if (args.values.contains("--browser") || args.values.contains("--browser-mode")) {
      if (args.operation!="launch" && args.operation!="launcher-launch") throw std::runtime_error("browser options apply only to macOS profile launch");
#if !__APPLE__
      throw std::runtime_error("browser options apply only to macOS profile launch");
#endif
      const auto option=[&](const char* name)->std::optional<std::string_view> {
        const auto item=args.values.find(name);
        return item==args.values.end() ? std::nullopt : std::optional<std::string_view>(item->second);
      };
      stfc::profiles::ParseBrowserLaunchOptions(option("--browser"),option("--browser-mode"));
    }
#if _WIN32
    if (args.operation=="--internal-user-import") {
      if (args.positional.size()!=2 || args.json || args.approve_elevation || !args.values.empty())
        throw std::runtime_error("invalid private import helper arguments");
      const auto arguments=args.positional[0]+" "+args.positional[1];
      stfc::profiles::RunUserImportHelper(std::wstring(arguments.begin(),arguments.end()));
      return 0;
    }
#endif
    if (args.operation=="users") {
      if (!args.positional.empty() || !args.values.empty() || args.archived || args.permanent)
        throw std::runtime_error("users accepts --json and --approve-elevation");
      Json query{{"operation","import-sources"}};
      auto response=Call(query);
      if (args.approve_elevation && response.value("ok",false) && response.value("requiresElevation",false)) {
#if _WIN32
        if (!ConfirmUserDiscovery()) response=Failure("import_cancelled", "User discovery was cancelled. No profile was created.");
        else {
          query["allowElevation"]=true;
          query["expectedDestinationSid"]=response.at("destinationUser").at("sid");
          response=Call(query);
        }
#endif
      }
      if (json_output) std::cout<<response.dump()<<'\n'; else std::cout<<response.dump(2)<<'\n';
      return response.value("ok",false)?0:1;
    }
    if (args.operation=="import") {
      if (args.positional.size()!=1 || args.archived || args.permanent
          || args.values.contains("--profile") || args.values.contains("--expected-revision")
          || args.values.contains("--expected-version") || args.values.contains("--output")
          || args.values.contains("--url") || args.values.contains("--ready-fd"))
        throw std::runtime_error("import requires one new display name and --user SID");
      Json query{{"operation","prepare-user-import"},{"name",args.positional[0]},
                 {"sourceUserSid",Required(args,"--user")}};
      if (args.values.contains("--root")) query["root"]=args.values.at("--root");
      if (args.values.contains("--game")) query["gameDirectory"]=args.values.at("--game");
      if (args.values.contains("--installation")) query["preferredInstallationId"]=args.values.at("--installation");
      auto response=Call(query);
      if (response.value("ok",false)) {
        const auto& plan=response.at("importPlan");
        // stderr leaves --json stdout machine-readable; permission facts are
        // still shown before any UAC request, including noninteractive callers.
        std::cerr<<"Import "<<plan.at("sourceUserName").get<std::string>()<<"'s STFC setup\n"
                 <<"We'll copy the saved STFC login and game settings into "<<plan.at("name").get<std::string>()
                 <<", a new profile for Windows user "<<plan.at("destinationUserName").get<std::string>()
                 <<". The original setup will stay as it is.\n";
        if (plan.at("requiresElevation").get<bool>()) {
          std::cerr<<plan.at("reason").get<std::string>()
                   <<" Windows may ask for an administrator's username and password.\n";
          if (!args.approve_elevation) response=Failure("elevation_required",
              "To continue and open the Windows permission prompt, rerun with --approve-elevation. No profile was created.");
#if _WIN32
          else if (!ConfirmImportElevation(plan)) response=Failure("import_cancelled",
              "Import was cancelled. No profile was created.");
#endif
        }
        if (response.value("ok",false)) {
          query["operation"]="import-user";
          query["expectedDestinationSid"]=plan.at("destinationUserSid");
          query["expectedInstallationRevision"]=plan.at("installationRevision");
          query["allowElevation"]=args.approve_elevation && plan.at("requiresElevation").get<bool>();
          response=Call(query);
        }
      }
      if (json_output) std::cout<<response.dump()<<'\n';else std::cout<<response.dump(2)<<'\n';
      return response.value("ok",false)?0:1;
    }
    if (args.values.contains("--user") || args.approve_elevation)
      throw std::runtime_error("--user applies to import; --approve-elevation applies to import or users");
    if (args.operation=="location") args.operation="catalog-location";
    if (args.operation=="default") args.operation="ensure-default";
    if (args.values.contains("--profile") && args.values.at("--profile")=="default") {
      Json query{{"operation","resolve-default"}};
      if (args.values.contains("--root")) query["root"]=args.values.at("--root");
      auto resolved=Call(query);
      if (!resolved.value("ok",false)) {
        if (json_output) std::cout<<resolved.dump()<<'\n'; else std::cerr<<resolved.dump(2)<<'\n';
        return 1;
      }
      args.values["--profile"]=resolved.at("profile").at("id").get<std::string>();
    }
    bool installation=false;
    if (args.operation=="game") {
      if (args.positional.size()!=1) throw std::runtime_error("game requires status, check, update, or recover");
      const std::map<std::string,std::string> operations{{"status","installation-status"},{"check","check-game-update"},
                                                       {"update","update-game"},{"recover","recover-game-update"}};
      const auto operation=operations.find(args.positional.front());
      if (operation==operations.end()) throw std::runtime_error("unknown game command");
      args.operation=operation->second;args.positional.clear();installation=true;
      if (!args.values.contains("--game") && !args.values.contains("--installation")) {
        Json query{{"operation","paths"},{"id",Required(args,"--profile")}};
        if (args.values.contains("--root")) query["root"]=args.values.at("--root");
        const auto choice=Call(query);
        if (!choice.value("ok",false)) {
          if (json_output) std::cout<<choice.dump()<<'\n';else std::cerr<<choice.dump(2)<<'\n';
          return 1;
        }
        const auto game=choice.at("profile").at("gameDirectory").get<std::string>();
        if (game.empty()) throw std::runtime_error("profile has no preferred installation; provide --game PATH");
        args.values["--game"]=game;
        const auto preferred=choice.at("profile").value("preferredInstallationId",std::string{});
        if (!preferred.empty()) args.values["--installation"]=preferred;
      }
      if (args.values.contains("--installation")) {
        Json lookup{{"operation","installation-paths"},{"installationId",args.values.at("--installation")}};
        if (args.values.contains("--root")) lookup["root"]=args.values.at("--root");
        const auto registered=Call(lookup);
        const bool recovery = args.operation == "installation-status" || args.operation == "recover-game-update";
        if (!registered.value("ok",false) || (!recovery && registered.at("installation").at("state")!="available"))
          throw std::runtime_error("the selected installation is missing, changed or unavailable; choose it explicitly");
        if (!args.values.contains("--game")) args.values["--game"]=registered.at("installation").at("gameDirectory").get<std::string>();
      }
      Required(args,"--game");
    }
    if (!installation && args.operation!="list" && args.operation!="create" && args.operation!="rename" && args.operation!="edit" && args.operation!="label"
        && args.operation!="archive" && args.operation!="restore" && args.operation!="delete"
        && args.operation!="launch" && args.operation!="launcher-launch" && args.operation!="launcher-state" && args.operation!="sessions" && args.operation!="shortcut" && args.operation!="catalog-location" && args.operation!="import-sources"
        && args.operation!="ensure-default" && args.operation!="resolve-default"
        && args.operation!="installations" && args.operation!="register-installation" && args.operation!="installation-paths")
      throw std::runtime_error("unknown command: "+args.operation);
    if ((args.operation=="catalog-location" || args.operation=="import-sources") && args.values.contains("--root"))
      throw std::runtime_error("location reports the OS-user root; omit --root");
    if (args.values.contains("--profile") && (args.operation=="list" || args.operation=="launcher-state" || args.operation=="create" || args.operation=="sessions" || args.operation=="catalog-location" || args.operation=="import-sources" || args.operation=="ensure-default" || args.operation=="resolve-default" || args.operation=="installations" || args.operation=="register-installation" || args.operation=="installation-paths"))
      throw std::runtime_error("--profile is not accepted for this command");
    if (args.values.contains("--output") && args.operation!="shortcut")
      throw std::runtime_error("--output applies only to shortcut");
    if (args.values.contains("--game") && !installation && args.operation!="create" && args.operation!="edit"
        && args.operation!="launch" && args.operation!="launcher-launch" && args.operation!="launcher-state" && args.operation!="shortcut" && args.operation!="register-installation")
      throw std::runtime_error("--game is not accepted for this command");
    Json request{{"operation",args.operation},{"archived",args.archived}};
    if (args.all_games) request["allGames"]=true;
    if (args.values.contains("--expected-revision") && args.operation!="rename" && args.operation!="edit" && args.operation!="label"
        && args.operation!="archive" && args.operation!="restore" && args.operation!="delete") {
#if __APPLE__
      if (args.operation!="launcher-launch") throw std::runtime_error("--expected-revision applies only to catalog mutations and launcher-launch");
      request["expectedRevision"]=Required(args,"--expected-revision");
#else
      throw std::runtime_error("--expected-revision applies only to catalog mutation commands");
#endif
    }
    if (args.values.contains("--expected-version") && args.operation!="update-game")
      throw std::runtime_error("--expected-version applies only to game update");
    if (args.values.contains("--url") || args.values.contains("--ready-fd"))
      throw std::runtime_error("browser guardian arguments require the internal browser command");
    if (args.values.contains("--installation") && !installation && args.operation!="create" && args.operation!="edit"
        && args.operation!="launch" && args.operation!="launcher-launch" && args.operation!="shortcut" && args.operation!="installation-paths")
      throw std::runtime_error("--installation is not accepted for this command");
    if (args.operation=="edit" && !args.values.contains("--game") && !args.values.contains("--installation"))
      throw std::runtime_error("edit requires --game PATH; use rename to change the display name");
    if (args.values.contains("--runtime")) {
#if __APPLE__
      if (args.operation!="launch" && args.operation!="launcher-launch") throw std::runtime_error("--runtime applies only to macOS profile launch");
      request["runtimeLibrary"]=args.values.at("--runtime");
#else
      throw std::runtime_error("--runtime applies only to macOS profile launch");
#endif
    }
    if (args.values.contains("--root")) request["root"]=args.values.at("--root");
    if (args.values.contains("--browser")) request["browser"]=args.values.at("--browser");
    if (args.values.contains("--browser-mode")) request["browserMode"]=args.values.at("--browser-mode");
    if (args.values.contains("--game")) request["gameDirectory"]=args.values.at("--game");
    if (args.values.contains("--installation"))
      request[(args.operation=="create" || args.operation=="edit")?"preferredInstallationId":"installationId"]=args.values.at("--installation");
    if (args.values.contains("--expected-version")) {
      const auto& version=args.values.at("--expected-version");
      if (version.empty() || version.size()>10 || version.find_first_not_of("0123456789")!=version.npos)
        throw std::runtime_error("--expected-version requires a positive game version number");
      const auto value=std::stoull(version);
      if (!value || value>2147483647) throw std::runtime_error("--expected-version is outside the supported range");
      request["expectedVersion"]=value;
    }
    if (args.operation=="create" || args.operation=="rename" || args.operation=="register-installation") {
      if (args.positional.size()!=1) throw std::runtime_error("provide one display name; quote names containing spaces");
      request["name"]=args.positional.front();
    } else if (!args.positional.empty()) throw std::runtime_error("unexpected positional argument");
    if (!installation && args.operation!="create" && args.operation!="list" && args.operation!="launcher-state" && args.operation!="sessions" && args.operation!="catalog-location" && args.operation!="import-sources" && args.operation!="ensure-default" && args.operation!="resolve-default" && args.operation!="installations" && args.operation!="register-installation" && args.operation!="installation-paths")
      request["id"]=Required(args,"--profile");
    if (args.operation=="installation-paths") Required(args,"--installation");
    if (args.operation=="register-installation") Required(args,"--game");
    if (args.operation=="delete") {
      if (!args.permanent || !args.archived) throw std::runtime_error("permanent deletion requires --archived --permanent");
      request["permanent"]=true;
    } else if (args.permanent) throw std::runtime_error("--permanent applies only to delete");
    if (args.archived && args.operation!="list" && args.operation!="launcher-state" && args.operation!="delete" && args.operation!="label")
      throw std::runtime_error("--archived applies only to list, launcher-state, label and delete");
    Json selected;
    if (args.operation=="rename" || args.operation=="edit" || args.operation=="label" || args.operation=="archive"
        || args.operation=="restore" || args.operation=="delete" || args.operation=="shortcut") {
      Json query{{"operation","list"},{"archived",args.operation=="restore" || args.archived}};
      if (request.contains("root")) query["root"]=request["root"];
      auto catalog=Call(query);
      if (!catalog.value("ok",false)) {
        if (json_output) std::cout<<catalog.dump()<<'\n'; else std::cerr<<catalog.dump(2)<<'\n';
        return 1;
      }
      for (const auto& profile:catalog.at("profiles"))
        if (profile.at("id")==request.at("id")) { selected=profile; break; }
      if (selected.is_null()) throw std::runtime_error("profile ID was not found in the requested catalog");
      request["expectedRevision"]=args.values.contains("--expected-revision")
          ? args.values.at("--expected-revision") : selected.at("revision").get<std::string>();
    }
    Json response;
    if (args.operation=="shortcut") {
#if _WIN32
      response=Shortcut(args,selected);
#else
      throw std::runtime_error("native macOS shortcut creation requires platform qualification");
#endif
    } else {
      if (args.operation=="launch") {
        Json query{{"operation","paths"},{"id",request.at("id")}};
        if (request.contains("root")) query["root"]=request["root"];
        auto selected_profile=Call(query);
        if (!selected_profile.value("ok",false)) response=selected_profile;
        else {
          if (selected_profile.at("profile").at("kind")=="windows-user") request["operation"]="launch-ordinary";
          response=Call(request);
        }
      } else response=Call(request);
    }
    if (json_output) std::cout<<response.dump()<<'\n';
    else if (!response.value("ok",false)) std::cerr<<response.dump(2)<<'\n';
    else if (response.contains("profiles")) {
      for (const auto& profile:response.at("profiles"))
        std::cout<<profile.at("id").get<std::string>()<<"  "<<profile.at("name").get<std::string>()<<'\n';
      if (response.contains("issues") && !response.at("issues").empty()) std::cerr<<response.at("issues").dump(2)<<'\n';
    } else std::cout<<response.dump(2)<<'\n';
    return response.value("ok",false)?0:1;
  } catch (const stfc::profiles::CatalogError& error) {
    const auto failure=stfc::profiles::detail::CatalogErrorJson(error);
    if (json_output) std::cout<<Json{{"apiVersion",2},{"ok",false},{"error",failure}}.dump()<<'\n';
    else {
      std::cerr<<"STFC Profiles: "<<error.what()<<'\n';
      if (failure.contains("diagnostics")) std::cerr<<failure.at("diagnostics").dump()<<'\n';
    }
    return 1;
  } catch (const std::exception& error) {
    if (json_output) std::cout<<Failure("invalid_command",error.what()).dump()<<'\n';
    else std::cerr<<"STFC Profiles: "<<error.what()<<"\nUse stfc-profiles --help for commands.\n";
    return 2;
  }
}
} // namespace
#if _WIN32
int wmain(int argc,wchar_t** argv)
{
  std::vector<std::string> input;
  for (int i=0;i<argc;++i) {
    const auto length=static_cast<int>(wcslen(argv[i]));
    const auto count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,argv[i],length,nullptr,0,nullptr,nullptr);
    if (count<0 || (length && !count)) return 2;
    std::string value(count,'\0');
    if (count && !WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,argv[i],length,value.data(),count,nullptr,nullptr)) return 2;
    input.push_back(std::move(value));
  }
  return Run(input);
}
#else
int main(int argc,char** argv) { return Run({argv,argv+argc}); }
#endif
