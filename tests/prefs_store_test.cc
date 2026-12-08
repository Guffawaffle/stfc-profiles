#include "stfc_profiles/catalog.h"
#include "stfc_profiles/prefs_store.h"
#include "stfc_profiles/session.h"
#include "../src/prefs_crypto.h"
#include <nlohmann/json.hpp>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#if _WIN32
#include <Windows.h>
#else
#include <cstdlib>
#include <unistd.h>
#endif
using namespace stfc::profiles;
using Json=nlohmann::json;
namespace {
namespace fs=std::filesystem;
void Check(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
template<class Action> void Throws(Action action,const char* message)
{ try { action(); } catch (const std::exception&) { return; } throw std::runtime_error(message); }
std::string Bytes(const fs::path& file)
{
  std::ifstream input(file,std::ios::binary);
  Check(input.is_open(),"synthetic preferences are unavailable");
  return {std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>()};
}
struct Fixture {
  fs::path root;
  std::vector<std::string> created_ids;
  Fixture() {
#if _WIN32
    wchar_t directory[MAX_PATH+1]{},file[MAX_PATH+1]{};
    auto length=GetTempPathW(MAX_PATH+1,directory);
    Check(length>0 && length<=MAX_PATH,"temporary directory unavailable");
    Check(GetTempFileNameW(directory,L"spp",0,file)!=0,"temporary path unavailable");
    root=file; fs::remove(root); fs::create_directory(root);
#else
    char directory[]="/tmp/stfc-profiles-prefs-XXXXXX";
    Check(mkdtemp(directory)!=nullptr,"temporary directory unavailable"); root=directory;
#endif
  }
  ~Fixture() {
#if __APPLE__
    for (const auto& id:created_ids) { try { detail::EraseProtectedPrefsIdentity(id); } catch (...) {} }
#endif
    std::error_code error; fs::remove_all(root,error);
  }
  Json Request(Json request) {
    request["apiVersion"]=1;
    const auto path=root.u8string(); request["root"]=std::string(path.begin(),path.end());
    if ((request.at("operation")=="archive" || request.at("operation")=="restore" || request.at("operation")=="delete")
        && !request.contains("expectedRevision")) {
      Json query{{"apiVersion",1},{"root",request.at("root")},{"operation","list"},
                 {"archived",request.at("operation")=="restore" || request.value("archived",false)}};
      const auto catalog=Json::parse(ExecuteCatalogRequest(query.dump()));
      for (const auto& profile:catalog.at("profiles"))
        if (profile.at("id")==request.at("id")) request["expectedRevision"]=profile.at("revision");
    }
    return Json::parse(ExecuteCatalogRequest(request.dump()));
  }
  std::string Create(const char* name) {
    auto response=Request({{"operation","create"},{"name",name}});
    Check(response.value("ok",false),response.dump().c_str());
    auto id=response.at("profile").at("id").get<std::string>();created_ids.push_back(id);return id;
  }
  fs::path File(std::string_view id) const { return root/"profiles"/std::string(id)/"player_prefs.bin"; }
};
void PersistenceAndEncryption()
{
  Fixture f; const auto id=f.Create("Synthetic Science");
  {
    SessionLease lease(f.root,id);
    ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    Check(!fs::exists(f.File(id)),"first use committed before hook readiness");
    store.FinishNewProfile();
    store.SetInt(u"int",42); store.SetFloat(u"float",-0.0f);
    store.SetString(u"token",u"SYNTHETIC_SECRET_12345");
    lease.MarkReady();
    Check(Bytes(f.File(id)).find("SYNTHETIC_SECRET_12345")==std::string::npos,"secret appeared as plaintext");
  }
  SessionLease lease(f.root,id);
  Check(lease.PreferencesInitialized(),"successful initialization was not bound to profile metadata");
  ProfilePrefsStore store(f.root,id,ProfileOpenMode::Existing,lease);
  Check(store.GetInt(u"int",-1)==42,"integer lost after reopen");
  Check(std::bit_cast<std::uint32_t>(store.GetFloat(u"float",1.0f))==std::bit_cast<std::uint32_t>(-0.0f),"float bits lost");
  Check(store.GetString(u"token")==u"SYNTHETIC_SECRET_12345","string lost after reopen");
  Check(store.GetInt(u"missing",19)==19,"Unity missing-key fallback changed");
  const auto bytes=Bytes(f.File(id)); store.SetInt(u"int",42); store.Save();
  Check(Bytes(f.File(id))==bytes,"unchanged value/save rewrote encrypted data");
}
void MissingEstablishedDataNeverReinitializes()
{
  Fixture f; const auto id=f.Create("Synthetic Missing");
  {
    SessionLease lease(f.root,id); ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.FinishNewProfile(); lease.MarkReady();
  }
  fs::remove(f.File(id)); auto marker=f.File(id);marker+=".initialized"; fs::remove(marker);
  SessionLease lease(f.root,id);
  Throws([&]{ ProfilePrefsStore empty(f.root,id,ProfileOpenMode::New,lease); },"metadata allowed replacement enrollment");
  Throws([&]{ ProfilePrefsStore empty(f.root,id,ProfileOpenMode::Resume,lease); },"metadata allowed empty resume");
  Throws([&]{ ProfilePrefsStore empty(f.root,id,ProfileOpenMode::Existing,lease); },"missing established data accepted");
  Check(!fs::exists(f.File(id)),"failure silently recreated account preferences");
}
void WrongIdentityAndLeaseRefused()
{
  Fixture f; const auto first=f.Create("Synthetic First"),second=f.Create("Synthetic Second");
  {
    SessionLease lease(f.root,first); ProfilePrefsStore store(f.root,first,ProfileOpenMode::New,lease);
    store.SetString(u"secret",u"synthetic one"); lease.MarkReady();
  }
  fs::copy_file(f.File(first),f.File(second));
  SessionLease lease(f.root,second);
  Throws([&]{ ProfilePrefsStore store(f.root,first,ProfileOpenMode::Existing,lease); },"mismatched lease accepted");
  Throws([&]{ ProfilePrefsStore store(f.root,second,ProfileOpenMode::Existing,lease); },"cross-ID ciphertext accepted");
  Check(fs::exists(f.File(second)),"failed cross-ID open destroyed evidence");
}
void StableLeaseExcludesWritersAndMoves()
{
  Fixture f;const auto first=f.Create("Synthetic A"),second=f.Create("Synthetic B");
  {
    SessionLease one(f.root,first),two(f.root,second);
    ProfilePrefsStore a(f.root,first,ProfileOpenMode::New,one),b(f.root,second,ProfileOpenMode::New,two);
    a.SetInt(u"account",1);b.SetInt(u"account",2);one.MarkReady();two.MarkReady();
    Throws([&]{ SessionLease duplicate(f.root,first); },"duplicate writer acquired live profile");
    const auto result=f.Request({{"operation","archive"},{"id",first}});
    Check(!result.value("ok",false),"active profile archived beneath writer");
  }
  auto archived=f.Request({{"operation","archive"},{"id",first}});
  Check(archived.value("ok",false),archived.dump().c_str());
  Check(fs::exists(f.root/"archives"/first/"player_prefs.bin"),"archive lost encrypted data");
  auto restored=f.Request({{"operation","restore"},{"id",first}});
  Check(restored.value("ok",false),restored.dump().c_str());
  SessionLease lease(f.root,first); ProfilePrefsStore a(f.root,first,ProfileOpenMode::Existing,lease);
  Check(a.GetInt(u"account",0)==1,"archive/restore changed immutable-ID preference identity");
}
void RecoveryValidatesBeforeReplacing()
{
  Fixture f;const auto id=f.Create("Synthetic Recovery");
  {
    SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.SetInt(u"durable",314);lease.MarkReady();
  }
  auto backup=f.File(id);backup+=".bak";fs::rename(f.File(id),backup);
  auto temporary=f.File(id);temporary+=".tmp.interrupted";std::ofstream(temporary)<<"partial";
  {
    SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::Existing,lease);
    Check(store.GetInt(u"durable",0)==314,"committed recovery value lost");
    Check(!fs::exists(backup) && !fs::exists(temporary),"recovery debris remained");
  }
  fs::rename(f.File(id),backup); std::ofstream(backup,std::ios::trunc)<<"invalid ciphertext";
  SessionLease lease(f.root,id);
  Throws([&]{ProfilePrefsStore store(f.root,id,ProfileOpenMode::Existing,lease);},"invalid backup restored");
  Check(fs::exists(backup) && !fs::exists(f.File(id)),"failed backup validation altered evidence");
}
void ExplicitBackupRepairPreservesEvidence()
{
  Fixture f; const auto id=f.Create("Synthetic Explicit Recovery");
  {
    SessionLease lease(f.root,id); ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.SetInt(u"account",731); store.SetString(u"token",u"SYNTHETIC_RECOVERED"); lease.MarkReady();
  }
  const auto good=Bytes(f.File(id));
  auto backup=f.File(id); backup+=".bak";
  fs::copy_file(f.File(id),backup);
  std::ofstream(f.File(id),std::ios::binary|std::ios::trunc)<<"damaged encrypted primary";
  const auto bad=Bytes(f.File(id));
  const auto repair_root=f.root/".";
  fs::path evidence;
  {
    SessionLease lease(f.root,id);
    Throws([&]{ ProfileRepairLease repair(f.root,id); },"repair acquired active writer profile");
    Throws([&]{ ProfilePrefsStore normal(f.root,id,ProfileOpenMode::Existing,lease); },
           "ordinary open silently replaced damaged primary");
  }
  {
    ProfileRepairLease lease(f.root,id);
    const auto status=ProfilePrefsStore::InspectRecovery(repair_root,id,lease);
    Check(status.primaryPresent && !status.primaryValid && !status.primaryProblem.empty()
          && status.backupPresent && status.backupValid && !status.backupMatchesPrimary,
          "backup inspection did not distinguish damaged primary from valid backup");
    Check(Bytes(f.File(id))==bad && Bytes(backup)==good,"inspection modified preferences");
    Throws([&]{ SessionLease normal(f.root,id); },"writer acquired profile during repair");
    evidence=ProfilePrefsStore::RestoreBackup(repair_root,id,lease);
    // The lease canonicalizes the root (for example /tmp to /private/tmp).
    Check(evidence.parent_path()==lease.Directory()
          && fs::equivalent(evidence.parent_path(),f.File(id).parent_path())
          && evidence.filename().string().starts_with("player_prefs.recovery."),
          "repair evidence escaped the held physical profile directory");
    Check(Bytes(evidence/"primary.bin")==bad && Bytes(evidence/"backup.bin")==good,
          "repair failed to preserve both original encrypted files");
    Check(Bytes(f.File(id))==good && Bytes(backup)==good,"repair lost backup or changed its ciphertext");
    const auto repaired=ProfilePrefsStore::InspectRecovery(f.root,id,lease);
    Check(repaired.primaryValid && repaired.backupValid && repaired.backupMatchesPrimary,
          "repaired store did not authenticate under original ID");
    Throws([&]{ ProfilePrefsStore::RestoreBackup(f.root,id,lease); },"identical repair was not a no-op");
  }
  {
    SessionLease lease(f.root,id); ProfilePrefsStore normal(f.root,id,ProfileOpenMode::Existing,lease);
    Check(normal.GetInt(u"account",0)==731 && normal.GetString(u"token")==u"SYNTHETIC_RECOVERED",
          "repair failed to preserve account preferences under original identity");
  }
  Check(Bytes(evidence/"primary.bin")==bad && Bytes(evidence/"backup.bin")==good,
        "normal store open erased explicit recovery evidence");
}
void ExplicitBackupRepairRejectsInvalidIdentity()
{
  Fixture f; const auto id=f.Create("Synthetic Repair Target"),other=f.Create("Synthetic Repair Source");
  for (const auto& current:{id,other}) {
    SessionLease lease(f.root,current); ProfilePrefsStore store(f.root,current,ProfileOpenMode::New,lease);
    store.SetString(u"identity",std::u16string(current.begin(),current.end())); lease.MarkReady();
  }
  auto backup=f.File(id); backup+=".bak"; fs::copy_file(f.File(other),backup);
  const auto original=Bytes(f.File(id)),wrong=Bytes(backup);
  ProfileRepairLease lease(f.root,id);
  const auto status=ProfilePrefsStore::InspectRecovery(f.root,id,lease);
  Check(status.primaryValid && status.backupPresent && !status.backupValid,
        "cross-ID backup passed recovery inspection");
  Throws([&]{ ProfilePrefsStore::RestoreBackup(f.root,id,lease); },"cross-ID backup restored");
  Throws([&]{ ProfilePrefsStore::InspectRecovery(f.root,other,lease); },"inspection accepted mismatched lease");
  Throws([&]{ ProfilePrefsStore::RestoreBackup(f.root,other,lease); },"repair accepted mismatched lease");
  Check(Bytes(f.File(id))==original && Bytes(backup)==wrong,"rejected repair changed original evidence");
  for (const auto& entry:fs::directory_iterator(f.File(id).parent_path()))
    Check(!entry.path().filename().string().starts_with("player_prefs.recovery."),
          "invalid backup created recovery output before authentication");
}
void ExplicitBackupRepairHandlesMissingAndHealthyPrimary()
{
  Fixture f; const auto id=f.Create("Synthetic Missing Repair");
  {
    SessionLease lease(f.root,id); ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.SetInt(u"value",11); lease.MarkReady();
  }
  auto backup=f.File(id); backup+=".bak"; fs::rename(f.File(id),backup);
  const auto good=Bytes(backup);
  fs::path evidence;
  {
    ProfileRepairLease lease(f.root,id);
    auto status=ProfilePrefsStore::InspectRecovery(f.root,id,lease);
    Check(!status.primaryPresent && status.backupValid,"missing primary backup was not inspectable");
    evidence=ProfilePrefsStore::RestoreBackup(f.root,id,lease);
    Check(Bytes(f.File(id))==good && Bytes(evidence/"backup.bin")==good
          && !fs::exists(evidence/"primary.bin"),"missing-primary repair lost its backup");
  }
  // Explicit rollback of a different healthy primary also preserves both versions.
  {
    SessionLease lease(f.root,id); ProfilePrefsStore newer(f.root,id,ProfileOpenMode::Existing,lease);
    newer.SetInt(u"value",22);
  }
  const auto newer=Bytes(f.File(id));
  fs::copy_file(evidence/"backup.bin",backup);
  {
    ProfileRepairLease lease(f.root,id);
    const auto second=ProfilePrefsStore::RestoreBackup(f.root,id,lease);
    Check(Bytes(second/"primary.bin")==newer && Bytes(second/"backup.bin")==good,
          "explicit healthy-primary rollback discarded a version");
  }
  {
    SessionLease lease(f.root,id); ProfilePrefsStore reopened(f.root,id,ProfileOpenMode::Existing,lease);
    Check(reopened.GetInt(u"value",0)==11,"explicit healthy-primary rollback used wrong version");
  }
}
#if _WIN32
void ExplicitBackupRepairKeepsEvidenceWhenReplacementFails()
{
  Fixture f; const auto id=f.Create("Synthetic Locked Repair");
  {
    SessionLease lease(f.root,id); ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.SetInt(u"value",91); lease.MarkReady();
  }
  auto backup=f.File(id); backup+=".bak"; fs::copy_file(f.File(id),backup);
  std::ofstream(f.File(id),std::ios::binary|std::ios::trunc)<<"damaged locked primary";
  const auto bad=Bytes(f.File(id)),good=Bytes(backup);
  ProfileRepairLease lease(f.root,id);
  auto locked=CreateFileW(f.File(id).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
  Check(locked!=INVALID_HANDLE_VALUE,"could not lock synthetic primary");
  try {
    Throws([&]{ ProfilePrefsStore::RestoreBackup(f.root,id,lease); },"repair replaced locked primary");
    Check(Bytes(f.File(id))==bad && Bytes(backup)==good,"failed replacement damaged retained originals");
    unsigned retained=0;
    for (const auto& entry:fs::directory_iterator(f.File(id).parent_path()))
      if (entry.path().filename().string().starts_with("player_prefs.recovery.")) {
        Check(Bytes(entry.path()/"backup.bin")==good,"failed replacement lost authenticated candidate"); ++retained;
      }
    Check(retained==1,"failed replacement did not retain recovery evidence");
  } catch (...) { CloseHandle(locked); throw; }
  CloseHandle(locked);
  const auto evidence=ProfilePrefsStore::RestoreBackup(f.root,id,lease);
  Check(Bytes(evidence/"primary.bin")==bad && Bytes(f.File(id))==good,"retry after unlock could not recover");
}
#endif
void InterruptedPreferencePublicationRemainsRepairable()
{
  Fixture f;const auto id=f.Create("Synthetic interrupted repair");
  {SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);store.SetInt(u"kept",9);store.FinishNewProfile();lease.MarkReady();}
  const auto good=Bytes(f.File(id));auto backup=f.File(id);backup+=".bak";
  std::ofstream(backup,std::ios::binary)<<good;std::ofstream(f.File(id),std::ios::binary)<<"damaged primary";
  ProfileRepairLease lease(f.root,id);
  const auto evidence=lease.Directory()/"player_prefs.recovery.interrupted";fs::create_directory(evidence);
  Throws([&]{detail::RestorePrefsBackup(backup,f.File(id),evidence,[]{throw std::runtime_error("interrupted before publication");});},"Preservation interruption was not injected");
  Check(fs::hard_link_count(f.File(id))==1,"Interrupted repair linked the installed primary to evidence");
  Check(Bytes(f.File(id))=="damaged primary"&&Bytes(backup)==good,"Interrupted repair changed original files");
  const auto status=ProfilePrefsStore::InspectRecovery(f.root,id,lease);Check(!status.primaryValid&&status.backupValid,"Interrupted repair blocked new inspection");
  const auto retry=ProfilePrefsStore::RestoreBackup(f.root,id,lease);
  Check(Bytes(retry/"primary.bin")=="damaged primary"&&Bytes(f.File(id))==good,"Interrupted repair could not retry");
}
void RootAliasesPreserveLeaseIdentity()
{
  Fixture f;const auto id=f.Create("Synthetic Root Alias");
  auto spelling=f.root;
#if _WIN32
  auto native=spelling.native();
  for (auto& ch:native) if (ch>=L'a' && ch<=L'z') ch-=L'a'-L'A';
  spelling=fs::path(native);
#endif
  SessionLease lease(f.root,id);ProfilePrefsStore store(spelling,id,ProfileOpenMode::New,lease);
  store.SetInt(u"alias-bound",27);
  Check(fs::is_regular_file(lease.Directory()/"player_prefs.bin"),"alias store did not use held directory authority");
  Fixture other;
  Throws([&]{ProfilePrefsStore wrong(other.root,id,ProfileOpenMode::New,lease);},"different physical root admitted through an existing lease");
  auto truncated=spelling.native();truncated.push_back(fs::path::value_type{});truncated+=fs::path("different").native();
  Throws([&]{ProfilePrefsStore wrong(fs::path(truncated),id,ProfileOpenMode::New,lease);},"NUL root spelling admitted through a truncated alias");
}
void InterruptedFirstUsePreservesCommittedValues()
{
  Fixture f;const auto id=f.Create("Synthetic Interrupted");
  {
    SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.SetInt(u"in-progress",7);
  }
  SessionLease lease(f.root,id);ProfilePrefsStore store(f.root,id,ProfileOpenMode::Resume,lease);
  Check(store.GetInt(u"in-progress",0)==7,"interrupted first use reset committed values");
  store.FinishNewProfile();lease.MarkReady();
}

void EstablishedVersionOneRemainsReadable()
{
  Fixture f; const auto id=f.Create("Synthetic Existing v1");
  {
    SessionLease lease(f.root,id); ProfilePrefsStore store(f.root,id,ProfileOpenMode::New,lease);
    store.SetInt(u"existing",314); store.SetFloat(u"decimal",1.75f); store.SetString(u"login",u"SYNTHETIC_V1");
    lease.MarkReady();
  }
  // Produce a synthetic previous-schema store: the typed layout is unchanged.
  auto plain=detail::ReadProtectedPrefs(f.File(id),id);
  Check(plain.size()>12,"synthetic store too short"); plain[8]=1;plain[9]=plain[10]=plain[11]=0;
  detail::WriteProtectedPrefs(f.File(id),id,plain,true);detail::WipePrefsBytes(plain);
  SessionLease lease(f.root,id); ProfilePrefsStore store(f.root,id,ProfileOpenMode::Existing,lease);
  Check(store.GetInt(u"existing",0)==314 && store.GetFloat(u"decimal",0)==1.75f
        && store.GetString(u"login")==u"SYNTHETIC_V1","existing schema1 profile lost during import upgrade");
  store.SetInt(u"existing",315);
  Check(store.GetString(u"login")==u"SYNTHETIC_V1","schema upgrade lost existing login");
}
void NativeImportRetainsUnitySemantics()
{
  Fixture f; const auto id=f.Create("Synthetic Imported");
  const auto directory=f.root/"profiles"/id;
  const auto staging=f.root/"profiles"/(".import-"+id);
  fs::create_directory(staging);
  auto meta=Json::parse(Bytes(directory/"metadata.json"));
  meta["preferencesInitialized"]=true;
  std::ofstream(staging/"metadata.json")<<meta.dump();
  fs::create_directory(staging/"logs");
  auto double_bytes=[](double value) {
    const auto bits=std::bit_cast<std::uint64_t>(value);
    std::vector<std::uint8_t> output;
    for (unsigned i=0;i<8;++i) output.push_back(static_cast<std::uint8_t>(bits>>(8*i)));
    return output;
  };
  std::vector<NativePreference> native{
    {u"integer",4,{0xff,0xff,0xff,0xff}},
    {u"decimal",4,double_bytes(150.25)},
    {u"ambiguous",3,{65,66,67,0}},
    {u"unicode",3,{0xf0,0x9f,0x9a,0x80,0}},
    {u"secret",3,{'S','Y','N','T','H','E','T','I','C','_','I','M','P','O','R','T',0}},
    {u"zero",3,{}}, {u"ascii-invalid-tail",1,{'A',0,0x80}},
    {u"permissive",3,{0xc0,0xaf,0}}, {u"byte80",3,{0x80,0}},
    {u"truncated",3,{0xf0,0}}, {u"cross-nul",3,{0xe2,0}},
    {u"unknown",7,{1,2,3,4,5}}
  };
  Throws([&]{ProfilePrefsStore::CreateImported(directory,id,native);},"published directory accepted as import staging");
  Throws([&]{ProfilePrefsStore::CreateImported(staging,id,{});},"empty preferences published");
  ProfilePrefsStore::CreateImported(staging,id,native);
  ProfilePrefsStore::ValidateImported(staging,id);
  fs::remove(staging/"player_prefs.bin.initialized");
  Throws([&]{ProfilePrefsStore::ValidateImported(staging,id);},"incomplete import marker accepted for publication");
  detail::InitializePrefsMarker(staging/"player_prefs.bin.initialized");
  Throws([&]{ProfilePrefsStore::ValidateImported(directory,id);},"published directory accepted as recovery import");
  Throws([&]{ProfilePrefsStore::ValidateImported(staging,"0123456789abcdef0123456789abcdef");},
         "mismatched import ID accepted during recovery validation");
  const auto original_import=Bytes(staging/"player_prefs.bin");
  std::ofstream(staging/"player_prefs.bin",std::ios::binary|std::ios::trunc)<<"partial import ciphertext";
  Throws([&]{ProfilePrefsStore::ValidateImported(staging,id);},"damaged import authenticated for recovery");
  Check(Bytes(staging/"player_prefs.bin")=="partial import ciphertext","failed import validation changed evidence");
  std::ofstream(staging/"player_prefs.bin",std::ios::binary|std::ios::trunc)<<original_import;
  Check(Bytes(staging/"player_prefs.bin").find("SYNTHETIC_IMPORT")==std::string::npos,"import secret persisted as plaintext");
  fs::remove_all(directory); fs::rename(staging,directory);
  {
    SessionLease lease(f.root,id);
    Check(lease.PreferencesInitialized(),"import omitted initialized metadata");
    ProfilePrefsStore store(f.root,id,ProfileOpenMode::Existing,lease);
    Check(store.GetInt(u"integer",0)==-1,"native int changed");
    Check(store.GetFloat(u"decimal",0)==150.25f,"8byte DWORD float truncated");
    Check(store.GetInt(u"decimal",99)==99,"native int accepted eight bytes");
    Check(store.GetInt(u"ambiguous",0)==0x00434241 && store.GetString(u"ambiguous")==u"ABC","binary value lost alternate getter interpretation");
    Check(store.GetString(u"unicode")==u"\U0001f680","native UTF8 Unicode lost");
    Check(!store.GetString(u"zero") && !store.GetString(u"ascii-invalid-tail"),"native string fallback changed");
    Check(store.GetString(u"permissive")==u"/" && store.GetString(u"byte80")==u"\u0080","Unity permissive decoding changed");
    Check(!store.GetString(u"truncated") && store.GetString(u"cross-nul")==u"\u2000","native decoder bound changed");
    Check(store.HasKey(u"unknown") && !store.GetString(u"unknown"),"unknown native value was dropped");
    store.SetInt(u"integer",72); store.SetFloat(u"decimal",1.25f);
  }
  SessionLease lease(f.root,id); ProfilePrefsStore reopened(f.root,id,ProfileOpenMode::Existing,lease);
  Check(reopened.GetInt(u"integer",0)==72 && reopened.GetFloat(u"decimal",0)==1.25f,"normal writes failed after import");
  Check(reopened.GetString(u"secret")==u"SYNTHETIC_IMPORT","imported login lost on save and restart");
}
} // namespace
int main()
{
  try {
    EstablishedVersionOneRemainsReadable();NativeImportRetainsUnitySemantics();PersistenceAndEncryption();MissingEstablishedDataNeverReinitializes();WrongIdentityAndLeaseRefused();
    StableLeaseExcludesWritersAndMoves();RecoveryValidatesBeforeReplacing();RootAliasesPreserveLeaseIdentity();InterruptedFirstUsePreservesCommittedValues();
    ExplicitBackupRepairPreservesEvidence();ExplicitBackupRepairRejectsInvalidIdentity();
    ExplicitBackupRepairHandlesMissingAndHealthyPrimary();InterruptedPreferencePublicationRemainsRepairable();
#if _WIN32
    ExplicitBackupRepairKeepsEvidenceWhenReplacementFails();
#endif
    std::cout<<"profile preference store tests passed\n";return 0;
  } catch (const std::exception& error) { std::cerr<<"profile preference tests failed: "<<error.what()<<'\n';return 1; }
}
