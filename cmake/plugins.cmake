# DAW plugins. src/plugin/clap_plugin.cpp and its window, plugin_gui.cpp, are the only plugin
# implementation: compiled once, the same objects are linked into every format.
#   PhysicalGuitar.clap   CLAP, no third-party code
#   PhysicalGuitar.vst3   VST3 bundle: clap-wrapper + VST3 SDK around the built-in CLAP
#   PhysicalGuitar.lv2    LV2 bundle: src/plugin/lv2_plugin.cpp around the built-in CLAP
# The SDKs are downloaded at configure time into <build>/_deps (pinned commits, licences in
# .licenses/). Turn a format off to configure without its download.

option(PHYSGUITAR_BUILD_VST3 "Build PhysicalGuitar.vst3 (downloads clap-wrapper, CLAP and the VST3 SDK)" ON)
option(PHYSGUITAR_BUILD_LV2 "Build PhysicalGuitar.lv2 (downloads the LV2 headers)" ON)

# Plugins carry their own C++ runtime, so they load on a PC without the VC++ redistributable.
# (Function scope: the app, tools and tests keep the default runtime.)
set(PG_PLUGIN_RUNTIME "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(physguitar_plugin OBJECT src/plugin/clap_plugin.cpp src/plugin/plugin_gui.cpp)
target_link_libraries(physguitar_plugin PUBLIC physguitar_core)
set_target_properties(physguitar_plugin PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    MSVC_RUNTIME_LIBRARY "${PG_PLUGIN_RUNTIME}"
)

# ---- CLAP ----
add_library(PhysicalGuitar_clap MODULE $<TARGET_OBJECTS:physguitar_plugin>)
set_target_properties(PhysicalGuitar_clap PROPERTIES
    OUTPUT_NAME "PhysicalGuitar"
    PREFIX ""
    SUFFIX ".clap"
    LINKER_LANGUAGE CXX
    MSVC_RUNTIME_LIBRARY "${PG_PLUGIN_RUNTIME}"
)
if(WIN32)
    add_executable(test_clap_host tests/test_clap_host.cpp)
    target_link_libraries(test_clap_host PRIVATE physguitar_core)
    add_executable(test_plugin_gui tests/test_plugin_gui.cpp)
    target_link_libraries(test_plugin_gui PRIVATE physguitar_core)
    add_dependencies(test_plugin_gui PhysicalGuitar_clap)
endif()

include(FetchContent)

# ---- VST3 ----
function(pg_add_vst3)
    # SOURCE_SUBDIR points nowhere on purpose: these are only downloaded, clap-wrapper configures them
    FetchContent_Declare(clap
        GIT_REPOSITORY https://github.com/free-audio/clap
        GIT_TAG e0657772aac32bb40ab383d9bc2e342ee77aab6a # 1.2.11
        SOURCE_SUBDIR download-only)
    FetchContent_Declare(vst3sdk
        GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk
        GIT_TAG 9fad9770f2ae8542ab1a548a68c1ad1ac690abe0 # v3.8.0_build_66 (MIT since 3.8)
        GIT_SUBMODULES base cmake pluginterfaces public.sdk
        SOURCE_SUBDIR download-only)
    FetchContent_MakeAvailable(clap vst3sdk)
    set(CLAP_SDK_ROOT "${clap_SOURCE_DIR}")
    set(VST3_SDK_ROOT "${vst3sdk_SOURCE_DIR}")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "${PG_PLUGIN_RUNTIME}")
    FetchContent_Declare(clap_wrapper
        GIT_REPOSITORY https://github.com/free-audio/clap-wrapper
        GIT_TAG c3a2531a5e66572b4246fc64271e2103d0de37bb # v0.18.0
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(clap_wrapper)

    # The wrapper finds the CLAP through the clap_entry export of its own binary, so the .vst3 does
    # not need the .clap to be installed. The class id is a hash of the CLAP plugin id: changing
    # that id would break saved projects (tests/test_vst3_host.cpp checks it).
    add_library(PhysicalGuitar_vst3 MODULE $<TARGET_OBJECTS:physguitar_plugin>)
    target_add_vst3_wrapper(
        TARGET PhysicalGuitar_vst3
        OUTPUT_NAME "PhysicalGuitar"
        WINDOWS_FOLDER_VST3 TRUE
        ASSET_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
        BUNDLE_IDENTIFIER "com.physicalguitar.synth.vst3"
        BUNDLE_VERSION "${PROJECT_VERSION}"
    )

    if(WIN32)
        set(host "${VST3_SDK_ROOT}/public.sdk/source/vst/hosting")
        add_executable(test_vst3_host tests/test_vst3_host.cpp
            ${host}/module.cpp ${host}/module_win32.cpp ${host}/hostclasses.cpp ${host}/eventlist.cpp
            ${host}/parameterchanges.cpp ${host}/pluginterfacesupport.cpp ${host}/connectionproxy.cpp
            ${host}/plugprovider.cpp)
        target_include_directories(test_vst3_host PRIVATE src)
        target_link_libraries(test_vst3_host PRIVATE base-sdk-vst3 ole32 shell32)
        target_compile_definitions(test_vst3_host PRIVATE NOMINMAX)
        set_target_properties(test_vst3_host PROPERTIES CXX_STANDARD 17) # the SDK's hosting code is not C++20
        add_dependencies(test_vst3_host PhysicalGuitar_vst3 PhysicalGuitar_clap)
    endif()
endfunction()

# ---- LV2 ----
function(pg_add_lv2)
    FetchContent_Declare(lv2
        GIT_REPOSITORY https://github.com/lv2/lv2
        GIT_TAG 0bcde338db1c63bbc503b4d1f6d7b55ed43154af # v1.18.10
        SOURCE_SUBDIR download-only)
    FetchContent_MakeAvailable(lv2)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "${PG_PLUGIN_RUNTIME}")
    set(bundle "${CMAKE_BINARY_DIR}/PhysicalGuitar.lv2")

    add_library(PhysicalGuitar_lv2 MODULE src/plugin/lv2_plugin.cpp $<TARGET_OBJECTS:physguitar_plugin>)
    target_link_libraries(PhysicalGuitar_lv2 PRIVATE physguitar_core)
    target_include_directories(PhysicalGuitar_lv2 SYSTEM PRIVATE "${lv2_SOURCE_DIR}/include")
    set_target_properties(PhysicalGuitar_lv2 PROPERTIES
        OUTPUT_NAME "PhysicalGuitar"
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${bundle}"
    )

    # The .ttl metadata is written by the plugin's own parameter list, so it cannot drift from it
    add_executable(physguitar_lv2_ttl tools/lv2_ttl.cpp $<TARGET_OBJECTS:physguitar_plugin>)
    target_link_libraries(physguitar_lv2_ttl PRIVATE physguitar_core)
    add_custom_command(TARGET PhysicalGuitar_lv2 POST_BUILD
        COMMAND physguitar_lv2_ttl "${bundle}" "$<TARGET_FILE_NAME:PhysicalGuitar_lv2>"
        VERBATIM)
    add_dependencies(PhysicalGuitar_lv2 physguitar_lv2_ttl)

    if(WIN32)
        add_executable(test_lv2_host tests/test_lv2_host.cpp)
        target_link_libraries(test_lv2_host PRIVATE physguitar_core)
        target_include_directories(test_lv2_host SYSTEM PRIVATE "${lv2_SOURCE_DIR}/include")
        add_dependencies(test_lv2_host PhysicalGuitar_lv2 PhysicalGuitar_clap)
    endif()
endfunction()

if(PHYSGUITAR_BUILD_VST3)
    pg_add_vst3()
endif()
if(PHYSGUITAR_BUILD_LV2)
    pg_add_lv2()
endif()
