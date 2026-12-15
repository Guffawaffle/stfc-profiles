#include "../src/macos/launch.h"
#include "stfc_profiles/catalog.h"
#include "stfc_profiles/prefs_store.h"
#include "stfc_profiles/session.h"
#include "stfc_profiles/macos_browser_policy.h"
#include "stfc_profiles/c_api.h"
#include "stfc_profiles/installation.h"
#include <CoreFoundation/CoreFoundation.h>
#include <nlohmann/json.hpp>
#include <libproc.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace stfc::profiles;
void Check(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
Json Call(Json request) {
  request["apiVersion"] = 2;
  return Json::parse(ExecuteCatalogRequest(request.dump()));
}
int main(int argc, char** argv)
{
  try {
    if (argc >= 3 && std::string_view(argv[1]) == "--ordinary-observer-fixture") {
      for (int i = 0; i < 500 && !fs::exists(argv[2]); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      return fs::exists(argv[2]) ? 0 : 190;
    }
    if (argc >= 5 && std::string_view(argv[1]) == "-stfc-profile" && std::string_view(argv[3]) == "-logFile") {
      Check(std::getenv("DYLD_INSERT_LIBRARIES") && !std::getenv("DYLD_LIBRARY_PATH"), "injection environment mismatch");
      Check(fs::current_path() == fs::canonical(argv[0]).parent_path(), "incorrect launch cwd");
      if (std::string_view(argv[2]) == "00000000000000000000000000000000") {
        std::vector<std::string_view> arguments;for(int i=1;i<argc;++i) arguments.push_back(argv[i]);
        if(const auto browser=ParseBrowserLaunchArguments(arguments))
          std::ofstream(std::string(argv[4])+".browser")<<BrowserAppToken(browser->app)<<' '<<BrowserModeToken(browser->mode);
        return 0;
      }
      SessionLease lease(DefaultCatalogRoot(), argv[2]);
      ProfilePrefsStore prefs(DefaultCatalogRoot(), argv[2], ProfileOpenMode::New, lease);
      prefs.SetString(u"synthetic", u"no account data"); prefs.FinishNewProfile(); lease.MarkReady();
      const auto stop = fs::path(argv[4]).string() + ".stop";
      for (int i = 0; i < 300 && !fs::exists(stop); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      return 0;
    }
    Check(argc == 2, "pass the synthetic runtime library");
    const auto runtime_api_test = fs::canonical(argv[0]).parent_path()
        / "mac-runtime-api-fixture.app/Contents/MacOS/mac-runtime-api-tests";
    Check(fs::is_regular_file(runtime_api_test), "isolated RuntimeApi regression executable missing");
    const auto runtime_api_child = fork();
    Check(runtime_api_child >= 0, "could not start isolated RuntimeApi regression");
    if (!runtime_api_child) {
      execl(runtime_api_test.c_str(), runtime_api_test.c_str(), static_cast<char*>(nullptr));
      _exit(190);
    }
    int runtime_api_status = 0;
    Check(waitpid(runtime_api_child, &runtime_api_status, 0) == runtime_api_child
          && WIFEXITED(runtime_api_status) && WEXITSTATUS(runtime_api_status) == 0,
          "isolated RuntimeApi regression failed");
    const auto library = fs::canonical(argv[1]);
    Check(detail::HasMacLaunchContract(library), "native runtime contract missing");
    Check(detail::HasMacBrowserContract(library), "native browser-choice contract missing");
    Check(!detail::HasMacLaunchContract(fs::canonical(argv[0])), "executable was accepted as a dylib");
    Check(!detail::HasMacBrowserContract(fs::canonical(argv[0])), "executable advertised a browser-choice runtime");
    char pattern[] = "/tmp/stfc-profiles-launch-XXXXXX";
    Check(mkdtemp(pattern), "fixture directory unavailable");
    const fs::path fixture = fs::canonical(pattern);
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code error; fs::remove_all(path, error); } } cleanup{fixture};
    const auto policy_domain = CFSTR("dev.stfc-profiles.synthetic-browser-policy");
    struct PolicyCleanup { CFStringRef domain; ~PolicyCleanup() {
      for(const auto key:{CFSTR("UserDataDir"),CFSTR("IncognitoModeAvailability"),CFSTR("InPrivateModeAvailability")})
        CFPreferencesSetAppValue(key, nullptr, domain);
      CFPreferencesAppSynchronize(domain);
    } } policy_cleanup{policy_domain};
    Check(MacBrowserAllowsPrivateStore("dev.stfc-profiles.synthetic-browser-policy"), "unmanaged browser rejected");
    CFPreferencesSetAppValue(CFSTR("UserDataDir"), CFSTR("/synthetic/shared-browser"), policy_domain);
    CFPreferencesAppSynchronize(policy_domain);
    Check(!MacBrowserAllowsPrivateStore("dev.stfc-profiles.synthetic-browser-policy"), "browser storage override accepted");
    CFPreferencesSetAppValue(CFSTR("UserDataDir"), nullptr, policy_domain); CFPreferencesAppSynchronize(policy_domain);
    for(const auto app:{BrowserApp::kChrome,BrowserApp::kEdge}) {
      const auto key=app==BrowserApp::kChrome?CFSTR("IncognitoModeAvailability"):CFSTR("InPrivateModeAvailability");
      CFPreferencesSetAppValue(key,nullptr,policy_domain);CFPreferencesAppSynchronize(policy_domain);
      Check(MacBrowserAllowsPrivateWindow("dev.stfc-profiles.synthetic-browser-policy",app),"unmanaged private window rejected");
      for(const int value:{0,1,2,-1,99}) {
        const auto number=CFNumberCreate(nullptr,kCFNumberIntType,&value);
        CFPreferencesSetAppValue(key,number,policy_domain);CFRelease(number);CFPreferencesAppSynchronize(policy_domain);
        Check(MacBrowserAllowsPrivateWindow("dev.stfc-profiles.synthetic-browser-policy",app)==(value==0||value==2),
              "private-window policy accepted disabled/unknown mode or rejected an allowed mode");
      }
      for(const auto malformed:{static_cast<CFPropertyListRef>(CFSTR("0")),static_cast<CFPropertyListRef>(kCFBooleanTrue)}) {
        CFPreferencesSetAppValue(key,malformed,policy_domain);CFPreferencesAppSynchronize(policy_domain);
        Check(!MacBrowserAllowsPrivateWindow("dev.stfc-profiles.synthetic-browser-policy",app),"malformed private-window policy was accepted");
      }
      const double fractional=0.5;const auto number=CFNumberCreate(nullptr,kCFNumberDoubleType,&fractional);
      CFPreferencesSetAppValue(key,number,policy_domain);CFRelease(number);CFPreferencesAppSynchronize(policy_domain);
      Check(!MacBrowserAllowsPrivateWindow("dev.stfc-profiles.synthetic-browser-policy",app),"floating-point private-window policy was accepted");
      CFPreferencesSetAppValue(key,nullptr,policy_domain);CFPreferencesAppSynchronize(policy_domain);
    }
    std::ifstream fixture_input(library,std::ios::binary);
    std::string legacy_bytes{std::istreambuf_iterator<char>(fixture_input),{}};
    std::size_t section=0,removed=0;
    while((section=legacy_bytes.find("__stfc_browser",section))!=std::string::npos) {
      legacy_bytes.replace(section,14,"__stfc_removed");section+=14;++removed;
    }
    Check(removed>0,"browser capability section absent from fixture bytes");
    const auto legacy=fixture/"legacy-contract.dylib";
    std::ofstream(legacy,std::ios::binary).write(legacy_bytes.data(),legacy_bytes.size());
    Check(detail::HasMacLaunchContract(legacy) && !detail::HasMacBrowserContract(legacy),
          "legacy launch support was accepted as explicit browser-choice support");
    const auto truncated = fixture / "broken.dylib";
    std::ofstream(truncated) << "not Mach-O";
    Check(!detail::HasMacLaunchContract(truncated), "malformed runtime accepted");
    Check(!detail::HasMacBrowserContract(truncated), "malformed runtime advertised browser choices");
    const auto marker = fixture / "injected.txt";
    setenv("STFC_PROFILES_TEST_INJECTION", marker.c_str(), 1);
    setenv("DYLD_LIBRARY_PATH", "/synthetic/untrusted", 1);
    const auto child = detail::SpawnMacProfile(fs::canonical(argv[0]), library,
        "00000000000000000000000000000000", fixture / "Player.log");
    struct Child { pid_t pid; ~Child() { if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, nullptr, 0); } } } owned{child};
    // This low-level helper starts normally, so its short-lived child may have
    // completed before the parent is scheduled again. The catalog path owns
    // the admission barrier; direct injection is verified after waitpid.
    int status = 0; Check(waitpid(child, &status, 0) == child, "child wait failed"); owned.pid = 0;
    Check(WIFEXITED(status) && WEXITSTATUS(status) == 0 && fs::exists(marker), "native injection/arguments failed");
    for(const auto app:{BrowserApp::kChrome,BrowserApp::kEdge}) for(const auto mode:{BrowserMode::kIsolated,BrowserMode::kIncognitoTest}) {
      const auto log=fixture/(std::string(BrowserAppToken(app))+"-"+std::string(BrowserModeToken(mode))+".log");
      owned.pid=detail::SpawnMacProfile(fs::canonical(argv[0]),library,
          "00000000000000000000000000000000",log,BrowserLaunchOptions{app,mode});
      Check(waitpid(owned.pid,&status,0)==owned.pid,"explicit-browser child wait failed");owned.pid=0;
      Check(WIFEXITED(status) && WEXITSTATUS(status)==0,"explicit browser flags were not accepted by the native child");
      std::ifstream result(log.string()+".browser");const std::string received{std::istreambuf_iterator<char>(result),{}};
      Check(received==std::string(BrowserAppToken(app))+" "+std::string(BrowserModeToken(mode)),
            "native launch changed explicit browser or mode arguments");
    }
    const auto browser_root = fixture / "browser-catalog";
    const auto browser_profile = Call({{"root", browser_root.string()}, {"operation", "create"}, {"name", "Synthetic browser"}}).at("profile");
    const auto browser_id = browser_profile.at("id").get<std::string>();
    const auto browser = fork();
    Check(browser >= 0, "synthetic browser fork failed");
    if (!browser) {
      setpgid(0, 0);
      if (fork() < 0) _exit(190);
      for (;;) pause();
    }
    owned.pid = browser;
    struct BrowserGroup { pid_t group; ~BrowserGroup() { if (group) kill(-group, SIGKILL); } } browser_group{browser};
    for (int i = 0; i < 100 && getpgid(browser) != browser; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    { BrowserLease guardian(browser_root, browser_id); guardian.MarkBrowserStarted(browser); }
    auto archive_request = Json{{"root", browser_root.string()}, {"operation", "archive"}, {"id", browser_id},
        {"expectedRevision", browser_profile.at("revision")}};
    Check(!Call(archive_request).value("ok", false), "guardian interruption lost browser exclusion");
    kill(browser, SIGKILL); waitpid(browser, nullptr, 0); owned.pid = 0;
    Check(!Call(archive_request).value("ok", false), "browser helper survived leader exit without data protection");
    kill(-browser, SIGKILL);
    browser_group.group = 0;
    Json archived;
    for (int i = 0; i < 100; ++i) {
      archived = Call(archive_request);
      if (archived.value("ok", false)) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    Check(archived.value("ok", false), "exited browser group left permanent lifecycle exclusion: " + archived.dump());
    // Catalog end-to-end uses only ephemeral CI runner state and its synthetic Keychain.
    if (std::getenv("STFC_PROFILES_TEST_KEYCHAIN_DIRECTORY")) {
      const auto game = fs::canonical(fixture) / "game"; fs::create_directory(game);
      const auto game_executable = game / "Star Trek Fleet Command";
      fs::copy_file(fs::canonical(argv[0]), game_executable);
      detail::CheckMacLoaderEntitlements(game_executable);
      const auto other_game = fixture / "other game";
      fs::create_directory(other_game);
      fs::copy_file(game_executable, other_game / game_executable.filename());
      const auto all_activity = [] {
        return Call({{"operation", "launcher-state"}, {"allGames", true}}).at("ordinaryActivity").get<std::string>();
      };
      const auto activity = [](const fs::path& directory) {
        const auto state = Call({{"operation", "launcher-state"}, {"gameDirectory", directory.string()}});
        Check(state.value("ok", false), state.dump());
        return state.at("ordinaryActivity").get<std::string>();
      };
      const auto wait_activity = [&](std::string_view expected) {
        for (int i = 0; i < 100; ++i) {
          if (activity(game) == expected) return;
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        throw std::runtime_error("ordinary observation did not reach " + std::string(expected));
      };
      Check(activity(game) == "stopped" && all_activity() == "stopped", "empty installation reported running");
      Check(Call({{"operation", "launcher-state"}, {"allGames", true}, {"gameDirectory", game.string()}})
                .at("error").at("code") == "invalid_request", "ambiguous ordinary activity scope accepted");
      std::vector<Json> profiles;
      std::vector<pid_t> children;
      struct Profiles {
        std::vector<Json>& items;
        std::vector<pid_t>& children;
        ~Profiles() {
          for (const auto& profile : items)
            std::ofstream(profile.at("logPath").get<std::string>() + ".stop") << "stop";
          for (const auto child : children) {
            bool exited = false;
            for (int i = 0; i < 100; ++i) {
              if (waitpid(child, nullptr, WNOHANG) == child) { exited = true; break; }
              std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!exited) { kill(child, SIGKILL); waitpid(child, nullptr, 0); }
          }
          for (const auto& profile : items) {
            try {
              const auto id = profile.at("id").get<std::string>();
              const auto paths = Call({{"operation", "paths"}, {"id", id}});
              const auto archived = Call({{"operation", "archive"}, {"id", id}, {"expectedRevision", paths.at("profile").at("revision")}});
              if (archived.value("ok", false)) Call({{"operation", "delete"}, {"id", id}, {"archived", true},
                  {"permanent", true}, {"expectedRevision", archived.at("profile").at("revision")}});
            } catch (...) {}
          }
        }
      } settle{profiles, children};
      for (int i = 0; i < 2; ++i) {
        const auto created = Call({{"operation", "create"}, {"name", "Synthetic Mac launch"}});
        Check(created.value("ok", false), created.dump()); profiles.push_back(created.at("profile"));
        const auto id = profiles.back().at("id");
        Json request{{"operation", "launch"}, {"id", id}, {"gameDirectory", game.string()}, {"runtimeLibrary", library.string()}};
        if (!i) {
          request["operation"] = "launcher-launch";
          request["browser"] = "chrome";
          request["browserMode"] = "isolated";
          request["expectedRevision"] = profiles.back().at("revision");
          const auto edited = Call({{"operation", "edit"}, {"id", id}, {"gameDirectory", other_game.string()},
                                    {"expectedRevision", profiles.back().at("revision")}});
          Check(edited.value("ok", false), edited.dump());
          void* update = nullptr;
          char* error = nullptr;
          Check(stfc_profiles_acquire_installation_update_lease_v1(nullptr, game.c_str(), &update, &error) == 0
                && update && !error, "writer-owned update access unavailable");
          struct Update { void* handle; ~Update() { stfc_profiles_release_installation_lease_v1(handle); } } held{update};
          Check(Call(request).at("error").at("code") == "stale_revision", "stale app choice reached installation access");
          request["expectedRevision"] = edited.at("revision");
          Check(Call(request).at("error").at("code") == "stale_revision", "catalog revision authorized profile launch");
          request["expectedRevision"] = edited.at("profile").at("revision");
          Check(Call(request).at("error").at("code") == "installation_changed", "wrong game authorized by revision alone");
          const auto restored = Call({{"operation", "edit"}, {"id", id}, {"gameDirectory", game.string()},
                                      {"expectedRevision", request.at("expectedRevision")}});
          Check(restored.value("ok", false), restored.dump());
          request["expectedRevision"] = restored.at("profile").at("revision");
          Check(!Call(request).value("ok", false), "profile launched during installation update access");
        }
        const auto launched = Call(request);
        if (launched.contains("processId")) children.push_back(launched.at("processId").get<pid_t>());
        Check(launched.value("ok", false) && launched.at("readiness") == "ready", launched.dump());
        request.erase("expectedRevision"); // First launch can update initialization metadata.
        Check(!Call(request).value("ok", false), "duplicate live profile launched");
        void* update = nullptr;
        char* error = nullptr;
        const auto result = stfc_profiles_acquire_installation_update_lease_v1(nullptr, game.c_str(), &update, &error);
        const bool update_refused = result != 0 && !update && error;
        stfc_profiles_free_v1(error);
        stfc_profiles_release_installation_lease_v1(update);
        Check(update_refused, "update access admitted beneath a live profile");
      }
      Check(Call({{"operation", "sessions"}}).at("sessions").size() == 2, "independent sessions missing");
      Check(activity(game) == "stopped" && all_activity() == "stopped", "named sessions counted as ordinary");
      const auto alias = fixture / "Alternate Game Name";
      const auto ordinary_stop = fixture / "ordinary.stop";
      const auto uncertain_stop = fixture / "uncertain.stop";
      fs::create_symlink(game_executable, alias);
      const auto spawn = [&](const fs::path& stop, const char* selector) {
        const auto pid = fork();
        Check(pid >= 0, "could not start the ordinary game fixture");
        if (!pid) {
          execl(alias.c_str(), "alternate label", "--ordinary-observer-fixture", stop.c_str(), selector,
                static_cast<char*>(nullptr));
          _exit(190);
        }
        return Child{pid};
      };
      auto uncertain = spawn(uncertain_stop, "-stfc-profile=invalid");
      wait_activity("unavailable");
      Check(all_activity() == "unavailable", "an ambiguous profile looked stopped across installations");
      auto ordinary = spawn(ordinary_stop, nullptr);
      wait_activity("running");
      Check(activity(other_game) == "stopped", "ordinary activity leaked between installations");
      Check(all_activity() == "running", "the other installation's ordinary game was missed");
      Check(Call({{"operation", "launcher-state"}}).at("ordinaryActivity") == "ordinary", "implicit state scanned games");
      const auto stop = [](Child& process, const fs::path& signal) {
        std::ofstream(signal) << "stop";
        int status = 0;
        Check(waitpid(process.pid, &status, 0) == process.pid, "ordinary game fixture did not stop");
        process.pid = 0;
        Check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "ordinary game fixture failed");
      };
      stop(ordinary, ordinary_stop);
      wait_activity("unavailable");
      stop(uncertain, uncertain_stop);
      wait_activity("stopped");
      Check(all_activity() == "stopped", "ordinary activity persisted across installations after exit");
    }
    std::cout << "macOS native launch tests passed\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
