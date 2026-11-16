// Synthetic GameAssembly exports: no client, profile store or account state.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace {
int domain;
int assembly;
int image;
int prefs_class;
const void* assemblies[] = {&assembly};
}

extern "C" {
void* il2cpp_domain_get() { return &domain; }
const void** il2cpp_domain_get_assemblies(const void* value, std::size_t* count)
{
  *count = value == &domain ? 1 : 0;
  return value == &domain ? assemblies : nullptr;
}
const void* il2cpp_assembly_get_image(const void* value) { return value == &assembly ? &image : nullptr; }
const char* il2cpp_image_get_name(const void* value)
{
  return value == &image ? "UnityEngine.CoreModule.dll" : nullptr;
}
void* il2cpp_class_from_name(const void* value, const char* space, const char* name)
{
  return value == &image && std::strcmp(space, "UnityEngine") == 0 && std::strcmp(name, "PlayerPrefs") == 0
      ? &prefs_class : nullptr;
}
const void* il2cpp_class_get_methods(void*, void**) { return nullptr; }
const char* il2cpp_method_get_name(const void*) { return nullptr; }
bool il2cpp_method_is_generic(const void*) { return false; }
bool il2cpp_method_is_inflated(const void*) { return false; }
std::uint32_t il2cpp_method_get_flags(const void*, std::uint32_t*) { return 0; }
std::uint32_t il2cpp_method_get_param_count(const void*) { return 0; }
const void* il2cpp_method_get_return_type(const void*) { return nullptr; }
const void* il2cpp_method_get_param(const void*, std::uint32_t) { return nullptr; }
bool il2cpp_type_is_byref(const void*) { return false; }
char* il2cpp_type_get_name(const void*) { return nullptr; }
void il2cpp_free(void*) {}
std::int32_t il2cpp_string_length(void*) { return 0; }
char16_t* il2cpp_string_chars(void*) { return nullptr; }
void* il2cpp_string_new_utf16(const char16_t*, std::int32_t) { return nullptr; }
void* stfc_profiles_fixture_class() { return &prefs_class; }
}
