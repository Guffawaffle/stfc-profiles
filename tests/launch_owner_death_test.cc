// Local failure fixture: compile production catalog in this TU with only the
// CreateProcess boundary paused after successful creation. No production fault
// option or operational catalog is used. See launch_owner_fixture.lua.
#include <Windows.h>
#include <shlobj.h>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
namespace fs=std::filesystem;
fs::path owner_checkpoint;
HRESULT WINAPI RecoverySHGetKnownFolderPath(REFKNOWNFOLDERID folder,DWORD,HANDLE,PWSTR* output)
{
  if(folder!=FOLDERID_LocalAppData)return E_INVALIDARG;
  wchar_t root[32768]{};const auto size=GetEnvironmentVariableW(L"STFC_OWNER_FIXTURE_ROOT",root,32768);
  if(!size||size>=32768)return E_FAIL;
  *output=static_cast<PWSTR>(CoTaskMemAlloc((size+1)*sizeof(wchar_t)));if(!*output)return E_OUTOFMEMORY;
  std::memcpy(*output,root,(size+1)*sizeof(wchar_t));return S_OK;
}
BOOL WINAPI RecoveryCreateProcessW(LPCWSTR app,LPWSTR command,LPSECURITY_ATTRIBUTES process_security,
    LPSECURITY_ATTRIBUTES thread_security,BOOL inherit,DWORD flags,LPVOID environment,LPCWSTR directory,
    LPSTARTUPINFOW startup,LPPROCESS_INFORMATION child)
{
  const auto result=CreateProcessW(app,command,process_security,thread_security,inherit,flags,environment,directory,startup,child);
  if(result&&!owner_checkpoint.empty()){
    auto writing=owner_checkpoint;writing+=".writing";
    std::ofstream output(writing);output<<child->dwProcessId<<' '<<flags;output.close();
    if(!output)throw std::runtime_error("Could not write disposable owner checkpoint");
    fs::rename(writing,owner_checkpoint); // Publish only the complete PID/flags.
    Sleep(INFINITE); // The parent deliberately kills this disposable owner.
  }
  return result;
}
#define CreateProcessW RecoveryCreateProcessW
#define SHGetKnownFolderPath RecoverySHGetKnownFolderPath
#include "../src/catalog.cc"
#undef CreateProcessW
#undef SHGetKnownFolderPath
#include <iostream>
namespace {
void Demand(bool value,const char* message){if(!value)throw std::runtime_error(message);}
std::wstring Q(const fs::path& path){return L"\""+path.wstring()+L"\"";}
fs::path Executable(){std::wstring path(32768,L'\0');path.resize(GetModuleFileNameW(nullptr,path.data(),32768));return fs::path(path);}
void WaitFile(const fs::path& path){for(int i=0;i<500&&!fs::exists(path);++i)std::this_thread::sleep_for(std::chrono::milliseconds(10));Demand(fs::exists(path),"Owner-death fixture checkpoint timed out");}
}
int main(int argc,char** argv)try{
  const auto self=Executable();
  if(self.filename()==L"prime.exe"){
    wchar_t root[32768]{};Demand(GetEnvironmentVariableW(L"STFC_OWNER_FIXTURE_ROOT",root,32768)>0,"Missing disposable root");
    const fs::path base(root);std::ofstream(base/"child-started")<<"running";
    std::unique_ptr<stfc::profiles::SessionLease> lease;
    if(argc>2&&std::string_view(argv[1])=="-stfc-profile"){
      lease=std::make_unique<stfc::profiles::SessionLease>(base/"STFC Profiles",argv[2]);
      stfc::profiles::ProfilePrefsStore prefs(base/"STFC Profiles",argv[2],stfc::profiles::ProfileOpenMode::New,*lease);
      prefs.SetInt(u"synthetic",1);prefs.FinishNewProfile();lease->MarkReady();
    }
    std::ofstream(base/"child-ready")<<"ready";WaitFile(base/"release");return 0;
  }
  if(argc==5&&std::string_view(argv[1])=="--owner"){
    const fs::path root=fs::u8path(argv[2]);owner_checkpoint=root/"created";
    const auto request=nlohmann::json{{"apiVersion",2},{"operation",std::string_view(argv[3])=="named"?"launch":"launch-ordinary"},
      {"root",(root/"STFC Profiles").string()},{"id",argv[4]},{"gameDirectory",(root/"game").string()}};
    const auto result=stfc::profiles::ExecuteCatalogRequest(request.dump());throw std::runtime_error(result);
  }
  Demand(argc==2,"Pass the disposable profile-aware runtime DLL");
  for(const auto* mode:{"named","ordinary"}){
    wchar_t temp[MAX_PATH+1]{};Demand(GetTempPathW(MAX_PATH+1,temp)>0,"No temporary path");
    const auto root=fs::path(temp)/(L"stfc-owner-"+std::to_wstring(GetCurrentProcessId())+L"-"+fs::path(mode).wstring());
    Demand(fs::create_directory(root),"Disposable fixture directory occupied");
    struct Cleanup{fs::path root;HANDLE owner=nullptr,child=nullptr;~Cleanup(){for(auto h:{owner,child})if(h){if(WaitForSingleObject(h,0)==WAIT_TIMEOUT){TerminateProcess(h,190);WaitForSingleObject(h,5000);}CloseHandle(h);}std::error_code error;fs::remove_all(root,error);}}cleanup{root};
    const auto game=root/"game";fs::create_directories(game/"prime_Data");fs::copy_file(self,game/"prime.exe");
    fs::copy_file(fs::u8path(argv[1]),game/"version.dll");
    std::ofstream(game/"GameAssembly.dll")<<"fixture";std::ofstream(game/"UnityPlayer.dll")<<"fixture";std::ofstream(game/".version")<<"&game=270";
    SetEnvironmentVariableW(L"STFC_OWNER_FIXTURE_ROOT",root.c_str());
    nlohmann::json create{{"apiVersion",2},{"operation",std::string_view(mode)=="named"?"create":"ensure-default"},{"root",(root/"STFC Profiles").string()}};
    if(std::string_view(mode)=="named")create["name"]="Synthetic owner death";
    auto created=nlohmann::json::parse(stfc::profiles::ExecuteCatalogRequest(create.dump()));
    Demand(created.value("ok",false),created.dump().c_str());const auto id=created.at("profile").at("id").get<std::string>();
    SetEnvironmentVariableW(L"STFC_OWNER_FIXTURE_ROOT",root.c_str());
    std::wstring command=Q(self)+L" --owner "+Q(root)+L" "+fs::path(mode).wstring()+L" "+fs::path(id).wstring();
    STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION owner{};
    Demand(CreateProcessW(self.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&owner),"Could not create disposable launch owner");
    cleanup.owner=owner.hProcess;CloseHandle(owner.hThread);WaitFile(root/"created");
    DWORD pid=0,flags=0;std::ifstream(root/"created")>>pid>>flags;
    cleanup.child=OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    Demand(cleanup.child&&!(flags&CREATE_SUSPENDED),"Catalog launch can orphan a suspended game");WaitFile(root/"child-started");
    Demand(TerminateProcess(cleanup.owner,71)&&WaitForSingleObject(cleanup.owner,5000)==WAIT_OBJECT_0,"Could not interrupt disposable launch owner");
    WaitFile(root/"child-ready");Demand(WaitForSingleObject(cleanup.child,0)==WAIT_TIMEOUT,"Child failed admission after owner death");
    std::ofstream(root/"release")<<"stop";Demand(WaitForSingleObject(cleanup.child,5000)==WAIT_OBJECT_0,"Disposable child did not close");
    SetEnvironmentVariableW(L"STFC_OWNER_FIXTURE_ROOT",nullptr);
    std::cout<<"Catalog "<<mode<<" child survives owner death without suspended orphan; named admission stays isolated\n";
  }
  return 0;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
