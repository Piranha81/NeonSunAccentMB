# Resolve supplied dependency sources or use the pinned upstream archives.
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

set(JUCE_ROOT "" CACHE PATH "Local JUCE 8.0.13 source directory")
if(NOT JUCE_ROOT)
    foreach(hint IN ITEMS "$ENV{JUCE_ROOT}" "$ENV{JUCE_DIR}" "${PROJECT_SOURCE_DIR}/JUCE")
        if(hint AND EXISTS "${hint}/modules/juce_core/juce_core.h")
            set(JUCE_ROOT "${hint}")
            break()
        endif()
    endforeach()
endif()

if(JUCE_ROOT)
    set(FETCHCONTENT_SOURCE_DIR_JUCE "${JUCE_ROOT}")
endif()

if(neonsun_platform STREQUAL "Windows")
    set(juce_archive windows)
    set(juce_sha 4095e585d3d89fc1b8fd8d38b41e96b59e3cfc79924b18b0fab3b4ec03e1251b)
elseif(neonsun_platform STREQUAL "macOS")
    set(juce_archive osx)
    set(juce_sha 527e9989bfc50c0475ff0c294448fe40a24227cbd085c9d1f185bfe0e6e290e5)
else()
    set(juce_archive linux)
    set(juce_sha 1935ac571979e96dc1b2b16f4aa49347d0ea6fdaeea8e0755028699a93179dfa)
endif()

FetchContent_Declare(JUCE
    URL "https://github.com/juce-framework/JUCE/releases/download/8.0.13/juce-8.0.13-${juce_archive}.zip"
    URL_HASH "SHA256=${juce_sha}"
    TLS_VERIFY TRUE
    TIMEOUT 120
)
if(FETCHCONTENT_SOURCE_DIR_JUCE)
    file(STRINGS "${FETCHCONTENT_SOURCE_DIR_JUCE}/CMakeLists.txt" juce_project
        REGEX "^project\\(JUCE VERSION 8\\.0\\.13 ")
    if(NOT juce_project)
        message(FATAL_ERROR "JUCE_ROOT must point to the JUCE 8.0.13 source directory.")
    endif()
endif()
FetchContent_MakeAvailable(JUCE)
