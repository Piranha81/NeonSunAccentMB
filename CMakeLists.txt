cmake_minimum_required(VERSION 3.22)

include(cmake/NeonSunVersion.cmake)
include(cmake/NeonSunToolchain.cmake)

project(Accent
    VERSION     ${NEONSUN_VERSION}
    DESCRIPTION "multi-band transient shaper"
    LANGUAGES   C CXX
)

# ---------------------------------------------------------------------------
# C++20, strict.
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(cmake/NeonSunPlatform.cmake)
list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(JUCE)

# ===========================================================================
# Target 1: accent_dsp  (pure C++20 static library, no JUCE)
# ===========================================================================
add_library(accent_dsp STATIC dsp/TransientShaper.cpp dsp/Crossover.cpp)

option(ACCENT_DF2T_PROBE "Use separate rounding for the offline crossover experiment" OFF)
if(ACCENT_DF2T_PROBE)
    if(NOT APPLE OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        message(FATAL_ERROR "The controlled DF2T probe requires Apple Clang")
    endif()
    set_property(SOURCE dsp/Crossover.cpp APPEND PROPERTY COMPILE_DEFINITIONS ACCENT_DF2T_PROBE)
endif()

target_include_directories(accent_dsp PUBLIC ${CMAKE_SOURCE_DIR}/dsp)
target_compile_features(accent_dsp PUBLIC cxx_std_20)
set_target_properties(accent_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Strict-but-portable warnings for the DSP core.
if(MSVC)
    target_compile_options(accent_dsp PRIVATE /W4 /permissive- /utf-8)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(accent_dsp PRIVATE -Wextra -Wall -Wpedantic)
endif()

# ===========================================================================
# Target 2: Accent  (JUCE plugin — VST3 primary, Standalone for UI)
# ===========================================================================
set(neonsun_id com.neonsun.accent)
set(neonsun_lv2 urn:neonsun:plugin:accent)
set(neonsun_prefix NeonSunAccentMB)

juce_add_plugin(Accent
    PRODUCT_NAME             "Accent"
    FORMATS                  ${plugin_formats}
    LV2URI                   "${neonsun_lv2}"
    PLUGIN_MANUFACTURER_CODE NsAC
    COMPANY_NAME             "NeonSun"
    PLUGIN_CODE              NsAC
    VST3_CATEGORIES          Fx
    IS_SYNTH                 FALSE
    NEEDS_MIDI_INPUT         FALSE
    NEEDS_MIDI_OUTPUT        FALSE
    COPY_PLUGIN_AFTER_BUILD  FALSE
)

target_compile_definitions(Accent PUBLIC ${neonsun_juce_definitions})
if(MSVC)
    target_compile_options(Accent PRIVATE /utf-8)
endif()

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
if(TARGET Accent_Standalone AND WIN32)
    set(ACC_STAND_WIN_LIBS comdlg32 dwmapi winmm wininet d3d11 dxguid
        gdi32 user32 version ws2_32 iphlpapi ole32 oleaut32 advapi32 setupapi
        propsys mfplat mfreadwrite mf)
    list(APPEND ACC_STAND_WIN_LIBS "$<$<CONFIG:Debug>:mfcore>")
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
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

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
target_compile_definitions(spectrum_bench PRIVATE ACC_SPECTRUM_PERF ${neonsun_juce_definitions})

if(MSVC)
    target_compile_options(spectrum_bench PRIVATE /W4 /permissive- /utf-8)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(spectrum_bench PRIVATE -Wextra -Wall -Wpedantic)
endif()
if(NEONSUN_BUILD_CLAP)
    include(NeonSunCLAP)
    clap_juce_extensions_plugin(TARGET Accent CLAP_ID "${neonsun_id}"
        CLAP_FEATURES audio-effect transient-shaper stereo)
    if(WIN32)
        target_link_libraries(Accent_CLAP PRIVATE Accent_rc_lib)
    endif()
endif()

set(neonsun_target Accent)
include(NeonSunMetadata)
