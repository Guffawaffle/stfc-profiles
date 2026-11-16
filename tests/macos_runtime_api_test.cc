#include "../adapters/community_mod/runtime_api.h"
#include <mach-o/dyld.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Model the full mod's exported API pointer variables. A global lookup finds
// their storage addresses, which must never be treated as executable entries.
extern "C" {
__attribute__((visibility("default"), used)) void* (*il2cpp_domain_get)() = nullptr;
__attribute__((visibility("default"), used)) const void** (*il2cpp_domain_get_assemblies)(const void*, std::size_t*) = nullptr;
__attribute__((visibility("default"), used)) const void* (*il2cpp_assembly_get_image)(const void*) = nullptr;
__attribute__((visibility("default"), used)) const char* (*il2cpp_image_get_name)(const void*) = nullptr;
__attribute__((visibility("default"), used)) void* (*il2cpp_class_from_name)(const void*, const char*, const char*) = nullptr;
__attribute__((visibility("default"), used)) const void* (*il2cpp_class_get_methods)(void*, void**) = nullptr;
__attribute__((visibility("default"), used)) const char* (*il2cpp_method_get_name)(const void*) = nullptr;
__attribute__((visibility("default"), used)) bool (*il2cpp_method_is_generic)(const void*) = nullptr;
__attribute__((visibility("default"), used)) bool (*il2cpp_method_is_inflated)(const void*) = nullptr;
__attribute__((visibility("default"), used)) std::uint32_t (*il2cpp_method_get_flags)(const void*, std::uint32_t*) = nullptr;
__attribute__((visibility("default"), used)) std::uint32_t (*il2cpp_method_get_param_count)(const void*) = nullptr;
__attribute__((visibility("default"), used)) const void* (*il2cpp_method_get_return_type)(const void*) = nullptr;
__attribute__((visibility("default"), used)) const void* (*il2cpp_method_get_param)(const void*, std::uint32_t) = nullptr;
__attribute__((visibility("default"), used)) bool (*il2cpp_type_is_byref)(const void*) = nullptr;
__attribute__((visibility("default"), used)) char* (*il2cpp_type_get_name)(const void*) = nullptr;
__attribute__((visibility("default"), used)) void (*il2cpp_free)(void*) = nullptr;
__attribute__((visibility("default"), used)) std::int32_t (*il2cpp_string_length)(void*) = nullptr;
__attribute__((visibility("default"), used)) char16_t* (*il2cpp_string_chars)(void*) = nullptr;
__attribute__((visibility("default"), used)) void* (*il2cpp_string_new_utf16)(const char16_t*, std::int32_t) = nullptr;
}

namespace {
using stfc::profiles::community_mod::detail::RuntimeApi;
namespace fs = std::filesystem;

void Check(bool condition, const char* message)
{
  if (!condition) throw std::runtime_error(message);
}

struct Module {
  void* handle;
  explicit Module(void* value) : handle(value) {}
  ~Module() { if (handle) dlclose(handle); }
  void Close() { Check(dlclose(handle) == 0, "could not release fixture host reference"); handle = nullptr; }
};

fs::path FixtureLibrary()
{
  std::vector<char> executable(32768);
  auto size = static_cast<std::uint32_t>(executable.size());
  Check(_NSGetExecutablePath(executable.data(), &size) == 0, "fixture executable path is unavailable");
  return fs::canonical(executable.data()).parent_path().parent_path() / "Frameworks/GameAssembly.dylib";
}

void CheckGlobalCollision()
{
  Check(dlsym(RTLD_DEFAULT, "il2cpp_domain_get") == static_cast<void*>(&il2cpp_domain_get),
        "fixture did not export the colliding domain pointer variable");
  Check(dlsym(RTLD_DEFAULT, "il2cpp_domain_get_assemblies") == static_cast<void*>(&il2cpp_domain_get_assemblies),
        "fixture did not export the colliding assembly pointer variable");
}
}

int main()
{
  try {
    const auto library = FixtureLibrary();
    Check(fs::is_regular_file(library), "synthetic GameAssembly is missing from the fixture app");
    CheckGlobalCollision();
    {
      Module unloaded(dlopen(library.c_str(), RTLD_NOLOAD | RTLD_NOW));
      Check(!unloaded.handle, "fixture GameAssembly was loaded before the admission check");
    }
    bool rejected = false;
    try { RuntimeApi absent; }
    catch (const std::exception&) { rejected = true; }
    Check(rejected, "global API symbols were accepted without the loaded GameAssembly");
    {
      Module unloaded(dlopen(library.c_str(), RTLD_NOLOAD | RTLD_NOW));
      Check(!unloaded.handle, "RuntimeApi loaded an absent GameAssembly instead of rejecting it");
    }

    Module host(dlopen(library.c_str(), RTLD_NOW | RTLD_GLOBAL));
    Check(host.handle, "could not load synthetic GameAssembly");
    const auto domain_get = reinterpret_cast<decltype(RuntimeApi::domain_get)>(dlsym(host.handle, "il2cpp_domain_get"));
    const auto assemblies = reinterpret_cast<decltype(RuntimeApi::domain_get_assemblies)>(
        dlsym(host.handle, "il2cpp_domain_get_assemblies"));
    const auto expected_class = reinterpret_cast<void*(*)()>(dlsym(host.handle, "stfc_profiles_fixture_class"));
    Check(domain_get && assemblies && expected_class, "synthetic GameAssembly exports are incomplete");
    CheckGlobalCollision();

    RuntimeApi api;
    // Check addresses before invoking anything: the old resolver fails safely
    // here rather than reproducing the player's branch into nonexecutable data.
    Check(api.domain_get == domain_get, "domain API resolved the host data symbol instead of GameAssembly code");
    Check(api.domain_get_assemblies == assemblies,
          "assembly API resolved the host data symbol instead of GameAssembly code");
    Check(api.Class("UnityEngine.CoreModule", "UnityEngine", "PlayerPrefs") == expected_class(),
          "module-bound API did not resolve the synthetic preference class");
    Check(!api.Class("missing", "UnityEngine", "PlayerPrefs"), "unknown assembly resolved a class");
    host.Close();
    Check(api.domain_get() == domain_get(), "RuntimeApi lost the module after its host reference was closed");
    Check(api.Class("UnityEngine.CoreModule", "UnityEngine", "PlayerPrefs") == expected_class(),
          "class resolution lost the module after its host reference was closed");
    std::cout << "macOS RuntimeApi module binding checks passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
