list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(Catch2)

add_executable(accent_tests DspCoreTests.cpp TransientValidationHarness.cpp)
target_compile_features(accent_tests PRIVATE cxx_std_20)
target_compile_options(accent_tests PRIVATE /EHsc)
target_link_libraries(accent_tests PRIVATE accent_dsp Catch2::Catch2WithMain)

add_test(NAME accent_tests COMMAND accent_tests)

# Isolated JUCE-linked target for APVTS layout checks (persisted settings).
# Never linked into the plugin; never runs on the audio thread.
add_executable(accent_param_tests ParamLayoutTests.cpp ../plugin/AudioParameters.cpp)
target_include_directories(accent_param_tests PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_features(accent_param_tests PRIVATE cxx_std_20)
target_compile_options(accent_param_tests PRIVATE /EHsc)
target_link_libraries(accent_param_tests PRIVATE
    accent_dsp
    juce::juce_audio_processors
    Catch2::Catch2WithMain)

add_test(NAME accent_param_tests COMMAND accent_param_tests)

# Processor-level latency/persistence tests (Step 3D). Reuses the already
# built plugin shared-code static lib plus the binary-data lib; needs the
# same JUCE module set as the plugin itself. Never runs on the audio thread.
add_executable(accent_proc_tests ProcLatencyTests.cpp)
target_include_directories(accent_proc_tests PRIVATE ${CMAKE_SOURCE_DIR})
target_compile_features(accent_proc_tests PRIVATE cxx_std_20)
target_compile_options(accent_proc_tests PRIVATE /EHsc)
target_link_libraries(accent_proc_tests PRIVATE
    "${CMAKE_BINARY_DIR}/Accent_artefacts/$<CONFIG>/Accent_SharedCode.lib"
    AccentResources
    accent_dsp
    juce::juce_audio_processors
    juce::juce_audio_basics
    juce::juce_dsp
    juce::juce_gui_basics
    juce::juce_graphics
    juce::juce_events
    juce::juce_core
    juce::juce_recommended_config_flags
    Catch2::Catch2WithMain)

add_test(NAME accent_proc_tests COMMAND accent_proc_tests)