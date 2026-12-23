set_project("stfc-profiles")
set_version("0.3.0")
set_languages("c++23")
set_runtimes("MT")
add_rules("mode.debug", "mode.release")

-- Retained as an explicit integration-evidence input; the adapter no longer
-- imports host headers, linked game assemblies, or host feature configuration.
option("community_mod_root")
    set_showmenu(true)
    set_description("Explicit consumer source root recorded by integration verification")
    set_default("")
option_end()
add_repositories("stfc-profiles-packages " .. path.join(os.scriptdir(), "xmake-packages"))
add_requires("spdlog", "spud v0.2.0-8")
includes("xmake/library.lua")

if is_plat("macosx") then
    target("mac-runtime-api-fixture")
        set_kind("shared")
        set_default(false)
        set_filename("GameAssembly.dylib")
        set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/mac-runtime-api-fixture.app/Contents/Frameworks")
        add_files("tests/macos_runtime_api_fixture.cc")
    target_end()
    target("mac-runtime-api-tests")
        set_kind("binary")
        set_default(false)
        set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/mac-runtime-api-fixture.app/Contents/MacOS")
        add_deps("mac-runtime-api-fixture", {inherit = false})
        add_files("tests/macos_runtime_api_test.cc")
        add_ldflags("-Wl,-export_dynamic", {force = true})
        set_exceptions("cxx")
    target_end()
    target("mac-launch-fixture")
        set_kind("shared")
        add_files("tests/macos_launch_fixture.cc")
    target_end()
    target("mac-launch-tests")
        set_kind("binary")
        add_deps("mac-launch-fixture", "mac-runtime-api-tests", {inherit = false})
        add_deps("stfc-profiles-core")
        add_files("tests/macos_launch_test.cc", "src/c_api.cc")
        set_exceptions("cxx")
    target_end()
end

for _, entry in ipairs({
    {"identity-tests", "tests/identity_test.cc"},
    {"consumer-smoke", "tests/consumer_smoke.cc"},
    {"prefs-store-tests", "tests/prefs_store_test.cc"},
    {"profile-label-tests", "tests/profile_label_test.cc"},
    {"catalog-tests", "tests/catalog_test.cc"},
    {"stfc-profiles", "cli/main.cc"}
}) do
    target(entry[1])
        set_kind("binary")
        add_deps("stfc-profiles-core")
        add_files(entry[2])
        set_exceptions("cxx")
        if is_plat("windows") then
            add_syslinks("uuid")
            if entry[1] == "catalog-tests" then add_deps("stfc-profiles-native", {inherit = false}) end
            if entry[1] == "stfc-profiles" then
                add_syslinks("comctl32")
                add_ldflags("/MANIFEST:EMBED", "/MANIFESTINPUT:" .. path.join(os.scriptdir(), "cli/windows.manifest"), {force = true})
            end
        end
    target_end()
end
if is_plat("windows") then
    target("maintenance-tests")
        set_kind("binary")
        set_default(false)
        set_encodings("utf-8")
        add_deps("stfc-profiles-core")
        add_files("tests/maintenance_test.cc")
        add_syslinks("user32")
        set_exceptions("cxx")
    target_end()
    target("user-import-transfer-tests")
        set_kind("binary")
        add_deps("stfc-profiles", "stfc-profiles-native", {inherit = false})
        add_files("tests/user_import_transfer_test.cc")
        add_packages("nlohmann_json")
        add_defines("NOMINMAX")
        add_syslinks("bcrypt", "advapi32")
        set_exceptions("cxx")
    target_end()
    target("user-import-source-tests")
        set_kind("binary")
        add_deps("stfc-profiles-core")
        add_files("tests/user_import_source_test.cc")
        set_exceptions("cxx")
    target_end()
    target("installation-tests")
        set_kind("binary")
        add_deps("stfc-profiles-core")
        add_files("tests/installation_test.cc")
        set_exceptions("cxx")
    target_end()
end
target("stfc-profiles-native")
    set_kind("shared")
    add_deps("stfc-profiles-core")
    add_files("src/c_api.cc")
    add_defines("STFC_PROFILES_EXPORTS")
    set_exceptions("cxx")
target_end()
if is_plat("windows") then
    target("stfc-profiles-windows-launcher")
        set_kind("static")
        set_default(false)
        set_encodings("utf-8")
        add_deps("stfc-profiles-core")
        add_files("adapters/windows_launcher/launcher.cc", "adapters/windows_launcher/maintenance.cc", "adapters/windows_launcher/panel.cc")
        add_syslinks("user32", "gdi32", "comctl32", "uxtheme", "dwmapi")
        set_exceptions("cxx")
    target_end()
    -- Local presentation fixtures supply their own catalog/coordinator sinks.
    -- Link the production view directly, never the real catalog/core owner.
    for _, entry in ipairs({
        {"windows-launcher-ui-tests", "launcher", "windows_launcher_ui_test"},
        {"windows-maintenance-ui-tests", "maintenance", "windows_maintenance_ui_test"}
    }) do
        target(entry[1])
            set_kind("binary")
            set_default(false)
            set_encodings("utf-8")
            set_exceptions("cxx")
            add_defines("NOMINMAX")
            add_includedirs("include")
            add_files("adapters/windows_launcher/" .. entry[2] .. ".cc", "tests/" .. entry[3] .. ".cc")
            if entry[2] == "launcher" then
                add_files("adapters/windows_launcher/maintenance.cc", "adapters/windows_launcher/panel.cc")
            end
            add_packages("nlohmann_json")
            add_syslinks("user32", "gdi32", "comctl32", "shell32", "ole32", "advapi32", "bcrypt", "uxtheme", "dwmapi", "gdiplus")
        target_end()
    end
end
target("stfc-profiles-community-mod-adapter")
    set_kind("static")
    set_default(false)
    add_deps("stfc-profiles-core")
    add_files("adapters/community_mod/*.cc")
    add_packages("spdlog", "spud")
    set_exceptions("cxx")
    add_defines("NOMINMAX")
    if is_plat("windows") then add_syslinks("shell32", "ole32", "advapi32", "uuid") end
target_end()
target("stfc-profiles-runtime")
    set_kind("shared")
    set_default(false)
    add_deps("stfc-profiles-community-mod-adapter")
    add_files("bootstrap/main.cc")
    add_packages("spud", "spdlog")
    set_exceptions("cxx")
    if is_plat("windows") then
        set_filename("version.dll")
        add_files("bootstrap/version.cc", "bootstrap/version.def")
        add_syslinks("shell32", "ole32", "advapi32", "uuid", "user32")
    end
target_end()

if is_plat("windows") then
    target("runtime-loader-tests")
        set_kind("binary")
        set_default(false)
        add_deps("stfc-profiles-runtime", {inherit = false})
        add_files("tests/runtime_loader_test.cc")
        set_exceptions("cxx")
    target_end()
end
