cmake_minimum_required(VERSION 3.22)

# Version is the single source of truth for the plugin version. It is also
# reflected in the macOS bundle / VST3 info via JUCE.
if(NOT DEFINED PLUGIN_VERSION)
    set(PLUGIN_VERSION "0.1.0")
endif()

project(Accent
    VERSION     ${PLUGIN_VERSION}
    DESCRIPTION "multi-band transient shaper"
    LANGUAGES   C CXX
)

# ---------------------------------------------------------------------------
# C++20, strict.
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Step 4N1: UTF-8 source/execution charset on MSVC. Non-ASCII literals
# (tooltip em-dashes, button glyphs) otherwise compile locale-dependently:
# different TUs can read the same bytes differently, silently breaking
# string equality (caught by the 4N1 tooltip asserts) and mojibaking
# displayed text. One flag, every target, ASCII unaffected.
if(MSVC)
    add_compile_options(/utf-8)
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Accent requires a 64-bit build. Use a 64-bit CMake"
                        " generator (e.g. \"Visual Studio 18 2026\" with -A x64).")
endif()

# ---------------------------------------------------------------------------
# Optional targets (stubs for later milestones).
#   ACC_ENABLE_CLANG/AAX are intentionally OFF for M1 and only prepared here.
#   - CLAP: requires clap-jarle-extension wrappers; added when integrated.
#   - AAX:  requires the Avid SDK + PACE; kept disabled.
# ---------------------------------------------------------------------------
option(ACC_ENABLE_CLAP "Build the CLAP target (requires wrapper tooling)" OFF)
option(ENABLE_JUCE_AAX  "Build the AAX target (requires Avid SDK/PACE)"   OFF)

# ---------------------------------------------------------------------------
# JUCE helpers + dependency resolution.
# ---------------------------------------------------------------------------
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(JUCE)

# ===========================================================================
# Target 1: accent_dsp  (pure C++20 static library, no JUCE)
# ===========================================================================
# Target 1: accent_dsp  (pure C++20 static library, no JUCE)
# ===========================================================================
add_library(accent_dsp STATIC dsp/TransientShaper.cpp dsp/Crossover.cpp)

target_include_directories(accent_dsp PUBLIC ${CMAKE_SOURCE_DIR}/dsp)
target_compile_features(accent_dsp PUBLIC cxx_std_20)
set_target_properties(accent_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Strict-but-portable warnings for the DSP core.
if(MSVC)
    target_compile_options(accent_dsp PRIVATE /W4 /permissive-)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(accent_dsp PRIVATE -Wextra -Wall -Wpedantic)
endif()

# ===========================================================================
# Target 2: Accent  (JUCE plugin — VST3 primary, Standalone for UI)
# ===========================================================================
set(PLUGIN_FORMATS "VST3" "Standalone")
if(APPLE)
    list(APPEND PLUGIN_FORMATS "AU")
endif()

juce_add_plugin(Accent
    PRODUCT_NAME             "Accent"
    FORMATS                  ${PLUGIN_FORMATS}
    PLUGIN_MANUFACTURER_CODE NsAC
    COMPANY_NAME             "NeonSun"
    PLUGIN_CODE              NsAC
    VST3_CATEGORIES          Fx
    IS_SYNTH                 FALSE
    NEEDS_MIDI_INPUT         FALSE
    NEEDS_MIDI_OUTPUT        FALSE
    COPY_PLUGIN_AFTER_BUILD  FALSE
)

target_compile_definitions(Accent PUBLIC JUCE_VST3_CAN_REPLACE_VST2=0)

juce_add_binary_data(AccentResources
    NAMESPACE BinaryData
    SOURCES
        ${CMAKE_SOURCE_DIR}/resources/NS_logo.svg
)

# The analyzer engine is display-only FP math (no audio, no state that needs
# bit-exactness): allow fast math + vectorization on its TU for the FFT hot
# path. No new CPU requirements (SSE2 baseline); affects analyzer only.
if(MSVC)
    set_source_files_properties(gui/SpectrumEngine.cpp PROPERTIES COMPILE_OPTIONS "/fp:fast")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set_source_files_properties(gui/SpectrumEngine.cpp PROPERTIES COMPILE_OPTIONS "-ffast-math")
endif()

target_sources(Accent PRIVATE
    plugin/PluginProcessor.cpp
    plugin/PluginProcessor.h
    plugin/AudioParameters.cpp
    plugin/AudioParameters.h
    plugin/SharedState.h
    gui/AccentLookAndFeel.cpp
    gui/AccentLookAndFeel.h
    gui/AccentEditor.cpp
    gui/AccentEditor.h
    gui/HeaderBar.cpp
    gui/HeaderBar.h
    gui/FooterBar.cpp
    gui/FooterBar.h
    gui/TransientBox.cpp
    gui/TransientBox.h
    gui/BandStrip.cpp
    gui/BandStrip.h
    gui/BandAccentPalette.h
    gui/IconButtons.cpp
    gui/IconButtons.h
    gui/BandArea.cpp
    gui/BandArea.h
    gui/CustomKnob.cpp
    gui/CustomKnob.h
    gui/SpectrumAnalyzer.cpp
    gui/SpectrumAnalyzer.h
    gui/SpectrumEngine.cpp
    gui/SpectrumEngine.h
    gui/SpectrumSettingsPanel.cpp
    gui/SpectrumSettingsPanel.h
    gui/HoverTooltip.cpp
    gui/HoverTooltip.h
)

target_include_directories(Accent PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/plugin
    ${CMAKE_SOURCE_DIR}/gui
    ${CMAKE_SOURCE_DIR}/dsp
)

target_link_libraries(Accent PRIVATE
    accent_dsp
    AccentResources
    juce::juce_audio_plugin_client
    juce::juce_audio_processors
    juce::juce_audio_basics
    juce::juce_dsp
    juce::juce_gui_basics
    juce::juce_graphics
    juce::juce_events
    juce::juce_core
    juce::juce_recommended_config_flags
)

# The JUCE standalone wrapper needs audio device + utility modules.
# Scoped to the standalone target only so the VST3 compile/link line is unchanged.
# Explicit Windows system libs (juceaide covers most but missing
# d3d11/dsound etc on some Win10/11 SDKs) — link explicitly to avoid
# "damaged or unreadable directory or file" on load.
if(WIN32)
    set(ACC_STAND_WIN_LIBS comdlg32 dwmapi winmm wininet d3d11 dxguid
        gdi32 user32 version ws2_32 iphlpapi ole32 oleaut32 advapi32 setupapi
        propsys mfplat mfreadwrite mf)
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND ACC_STAND_WIN_LIBS mfcore)
    endif()
endif()
if(TARGET Accent_Standalone)
    # Make sure the standalone subsystem is explicitly WINDOWS so the loader
    # recognises mainCRTStartup and Windows does not report the file as damaged.
    set_target_properties(Accent_Standalone PROPERTIES
        WIN32_EXECUTABLE TRUE
    )
    target_link_libraries(Accent_Standalone PRIVATE
        AccentResources
        juce::juce_audio_utils
        juce::juce_audio_devices
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
    )
    if(WIN32)
        target_link_libraries(Accent_Standalone PRIVATE ${ACC_STAND_WIN_LIBS})
    endif()
endif()

# ===========================================================================
# Target 3: tests  (Catch2, headless)
# ===========================================================================
enable_testing()
add_subdirectory(tests)

# ===========================================================================
# Target 4: spectrum_bench (headless engine CPU measurement, not shipped)
# ===========================================================================
juce_add_console_app(spectrum_bench
    PRODUCT_NAME "spectrum_bench"
)

target_sources(spectrum_bench PRIVATE
    tools/spectrum_bench.cpp
    gui/SpectrumEngine.cpp
)

target_include_directories(spectrum_bench PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/gui
    ${CMAKE_SOURCE_DIR}/plugin
    ${CMAKE_SOURCE_DIR}/dsp
)

target_compile_features(spectrum_bench PRIVATE cxx_std_20)

target_link_libraries(spectrum_bench PRIVATE
    juce::juce_dsp
    juce::juce_events
    juce::juce_core
    juce::juce_recommended_config_flags
)

# Perf instrumentation (worker CPU nanos) only in this tool, never the plugin.
target_compile_definitions(spectrum_bench PRIVATE ACC_SPECTRUM_PERF)

if(MSVC)
    target_compile_options(spectrum_bench PRIVATE /W4 /permissive-)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(spectrum_bench PRIVATE -Wextra -Wall -Wpedantic)
endif()