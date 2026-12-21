cmake_minimum_required(VERSION 3.22)
project(PhysicalGuitar VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Header-only / modular core physics engine library
add_library(physguitar_core INTERFACE)
target_include_directories(physguitar_core INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(MSVC)
    target_compile_options(physguitar_core INTERFACE
        /W4
        /O2
        /arch:AVX2
        /fp:precise
        /DNOMINMAX
        /D_USE_MATH_DEFINES
    )
else()
    target_compile_options(physguitar_core INTERFACE
        -Wall -Wextra -O3 -march=native
    )
endif()

# Milestone 1 & 2: Automated physical verification & benchmark suite
add_executable(physguitar_tests tests/test_physics.cpp)
target_link_libraries(physguitar_tests PRIVATE physguitar_core)

# Expressive-technique verification (harmonics, legato, bends, tremolo, slides, performance layer)
add_executable(physguitar_technique_tests tests/test_techniques.cpp)
target_link_libraries(physguitar_technique_tests PRIVATE physguitar_core)

# DSP verification: partitioned convolver, user IR slot, WAV I/O, mic/piezo filter design
add_executable(physguitar_dsp_tests tests/test_dsp.cpp)
target_link_libraries(physguitar_dsp_tests PRIVATE physguitar_core)

# Feature tests: strum mode & chord voicing, string counts / bass / fretless, presets, visualizer
add_executable(physguitar_feature_tests tests/test_features.cpp)
target_link_libraries(physguitar_feature_tests PRIVATE physguitar_core)

# Offline mic/piezo transfer-filter designer for the acoustic user IR slot
add_executable(physguitar_irtool tools/ir_tool.cpp)
target_link_libraries(physguitar_irtool PRIVATE physguitar_core)

# Parametric guitar setups: preset templates, string tensions, audition renders
add_executable(physguitar_setup tools/setup_tool.cpp)
target_link_libraries(physguitar_setup PRIVATE physguitar_core)

# Headless audio showcase renderer
add_executable(physguitar_render tools/render_demos.cpp)
target_link_libraries(physguitar_render PRIVATE physguitar_core)

# Guitar Pro tab tool: parse scan, track info, offline render through the engine
add_executable(physguitar_tabtool tools/tab_tool.cpp)
target_link_libraries(physguitar_tabtool PRIVATE physguitar_core)

# Guitar Pro tab player unit tests (looping, progressive speed trainer, clock generation)
add_executable(physguitar_tab_tests tests/test_tab_player.cpp)
target_link_libraries(physguitar_tab_tests PRIVATE physguitar_core)

# Milestone 3A: Real-Time CLAP 1.2.2 DAW Instrument Plugin (PhysicalGuitar.clap)
add_library(PhysicalGuitar_clap SHARED src/plugin/clap_plugin.cpp)
target_link_libraries(PhysicalGuitar_clap PRIVATE physguitar_core)
set_target_properties(PhysicalGuitar_clap PROPERTIES
    OUTPUT_NAME "PhysicalGuitar"
    PREFIX ""
    SUFFIX ".clap"
)

# Milestone 3B: Real-Time Windows WASAPI + MIDI Standalone Desktop Simulator App
if(WIN32)
    add_executable(PhysicalGuitarApp WIN32 src/app/standalone_main.cpp)
    target_link_libraries(PhysicalGuitarApp PRIVATE physguitar_core ole32 winmm gdi32 user32 gdiplus dwmapi avrt)

    add_executable(test_clap_host tests/test_clap_host.cpp)
    target_link_libraries(test_clap_host PRIVATE physguitar_core)

    add_executable(test_audio_output tests/test_audio_output.cpp)
    target_link_libraries(test_audio_output PRIVATE physguitar_core ole32 winmm avrt)
endif()
