list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(Catch2)

add_executable(accent_tests DspCoreTests.cpp)
target_compile_features(accent_tests PRIVATE cxx_std_20)
target_compile_options(accent_tests PRIVATE /EHsc)
target_link_libraries(accent_tests PRIVATE accent_dsp Catch2::Catch2WithMain)

add_test(NAME accent_tests COMMAND accent_tests)