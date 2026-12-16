list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(Catch2)

add_executable(accent_tests DspCoreTests.cpp TransientValidationHarness.cpp)
target_compile_features(accent_tests PRIVATE cxx_std_20)
target_link_libraries(accent_tests PRIVATE accent_dsp Catch2::Catch2WithMain)

add_test(NAME accent_tests COMMAND accent_tests)
set_tests_properties(accent_tests PROPERTIES TIMEOUT 1200)

# Isolated JUCE-linked target for APVTS layout checks (persisted settings).
# Never linked into the plugin; never runs on the audio thread.
add_executable(accent_param_tests ParamLayoutTests.cpp ../plugin/AudioParameters.cpp)
target_compile_features(accent_param_tests PRIVATE cxx_std_20)
target_link_libraries(accent_param_tests PRIVATE
    accent_dsp
    juce::juce_audio_processors
    Catch2::Catch2WithMain)

add_test(NAME accent_param_tests COMMAND accent_param_tests)

# Processor-level latency/persistence tests (Step 3D). Reuses the already
# built plugin shared-code static lib plus the binary-data lib; needs the
# same JUCE module set as the plugin itself. Never runs on the audio thread.
add_executable(accent_proc_tests ProcLatencyTests.cpp EditorLifetimeTests.cpp)
target_compile_features(accent_proc_tests PRIVATE cxx_std_20)
target_link_libraries(accent_proc_tests PRIVATE
    Accent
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
    Catch2::Catch2)

add_test(NAME accent_proc_tests COMMAND accent_proc_tests)
foreach(target IN ITEMS accent_tests accent_param_tests accent_proc_tests)
    target_compile_definitions(${target} PRIVATE ${neonsun_juce_definitions})
    if(MSVC)
        target_compile_options(${target} PRIVATE /EHsc /utf-8)
    endif()
endforeach()

if(NOT WIN32)
    target_compile_definitions(accent_proc_tests PRIVATE JUCE_MODAL_LOOPS_PERMITTED=1)
endif()

# This regression uses frozen little-endian fixture data and NumPy FFTs.
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(accent_dsp_checker "${CMAKE_CURRENT_SOURCE_DIR}/dsp_equivalence.py")
set(accent_dsp_reference "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/dsp-windows-reference.zip")
add_test(NAME accent_dsp_equivalence
    COMMAND "${Python3_EXECUTABLE}" "${accent_dsp_checker}"
        --reference "${accent_dsp_reference}" --executable "$<TARGET_FILE:accent_tests>")
add_test(NAME accent_dsp_negative_controls
    COMMAND "${Python3_EXECUTABLE}" "${accent_dsp_checker}"
        --reference "${accent_dsp_reference}" --negative-controls)
set_tests_properties(accent_dsp_equivalence accent_dsp_negative_controls PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "OPENBLAS_NUM_THREADS=1")
