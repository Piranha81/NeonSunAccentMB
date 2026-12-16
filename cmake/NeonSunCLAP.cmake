# Keep the wrapper and its two CLAP gitlinks pinned to exact upstream snapshots.
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
set(CLAP_JUCE_ROOT "" CACHE PATH "Local pinned clap-juce-extensions with its CLAP dependencies")
set(CLAP_ARCHIVE_DIR "" CACHE PATH "Directory containing the three pinned CLAP archives")

function(neonsun_clap_archive name repository commit checksum dest)
    set(archive "${repository}-${commit}.tar.gz")
    set(url "https://codeload.github.com/free-audio/${repository}/tar.gz/${commit}")
    if(CLAP_ARCHIVE_DIR)
        set(url "${CLAP_ARCHIVE_DIR}/${archive}")
    endif()
    FetchContent_Declare(${name}
        URL "${url}"
        DOWNLOAD_NAME "${archive}"
        URL_HASH "SHA256=${checksum}"
        TLS_VERIFY TRUE
        TIMEOUT 120
        SOURCE_DIR "${dest}"
        SOURCE_SUBDIR _neonsun_download_only
    )
    FetchContent_MakeAvailable(${name})
endfunction()

if(CLAP_JUCE_ROOT)
    set(neonsun_clap_source "${CLAP_JUCE_ROOT}")
else()
    set(neonsun_clap_source "${FETCHCONTENT_BASE_DIR}/neonsun-clap-src")
    neonsun_clap_archive(neonsun_clap clap-juce-extensions
        9fbefae3d9c3d130aafb558c1ec15427a4bd24be
        bcb1693c8eb87c47c2f8d5f402f2a0db0322d4fe74b569a89cd64ea99ee8d469 "${neonsun_clap_source}")
    neonsun_clap_archive(neonsun_clap_core clap
        29ffcc273be7c7c651f6c9953b99e69700e2387a
        f8c9aaf318b00e989111630b4cf1118b235bec2059904c3cd1806e71b8e37ff0 "${neonsun_clap_source}/clap-libs/clap")
    neonsun_clap_archive(neonsun_clap_helpers clap-helpers
        a61bcdf0ecc2c8db1e80bfe8bf9cb7e8d9fd2bbc
        48d24c9ad5e22b36040c500198a979aa25d2d7005d76f98a9edbbee0b86a102d "${neonsun_clap_source}/clap-libs/clap-helpers")
endif()

foreach(component IN ITEMS "." "clap-libs/clap" "clap-libs/clap-helpers")
    if(NOT EXISTS "${neonsun_clap_source}/${component}/CMakeLists.txt")
        message(FATAL_ERROR "The pinned CLAP sources are incomplete: ${neonsun_clap_source}/${component}")
    endif()
endforeach()
# These optional upstream paths may acquire further repositories.
set(CLAP_JUCE_EXTENSIONS_BUILD_EXAMPLES OFF)
set(CLAP_BUILD_TESTS OFF)
set(CLAP_HELPERS_BUILD_TESTS OFF)
set(CLAP_HELPERS_DOWNLOAD_DEPENDENCIES OFF)
add_subdirectory("${neonsun_clap_source}" "${PROJECT_BINARY_DIR}/clap-juce-extensions" EXCLUDE_FROM_ALL)

# The pinned wrapper restores JUCE state without notifying the CLAP host.
# Build a patched copy so the verified archive and supplied source tree stay intact.
set(wrapper_dir "${neonsun_clap_source}/src/wrapper")
set(patched_dir "${PROJECT_BINARY_DIR}/clap-juce-extensions/patched-wrapper")
set(wrapper_file "${wrapper_dir}/clap-juce-wrapper.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${wrapper_file}")
file(READ "${wrapper_file}" wrapper_code)
set(restore_call "        processor->setStateInformation(chunkMemory.getData(), (int)chunkMemory.getSize());")
string(FIND "${wrapper_code}" "${restore_call}" state_restore_offset)
if(state_restore_offset EQUAL -1)
    message(FATAL_ERROR "The pinned CLAP state-load call has changed")
endif()
string(REPLACE "${restore_call}" [=[        processor->setStateInformation(chunkMemory.getData(), (int)chunkMemory.getSize());
        if (_host.canUseParams())
            _host.paramsRescan(CLAP_PARAM_RESCAN_VALUES);]=] wrapper_code "${wrapper_code}")
file(CONFIGURE OUTPUT "${patched_dir}/clap-juce-wrapper.cpp" CONTENT "@wrapper_code@" @ONLY)
if(APPLE)
    configure_file("${wrapper_dir}/clap-juce-mac.mm" "${patched_dir}/clap-juce-mac.mm" COPYONLY)
    set(wrapper_entry clap-juce-mac.mm)
else()
    set(wrapper_entry clap-juce-wrapper.cpp)
endif()
set_property(TARGET clap_juce_sources PROPERTY INTERFACE_SOURCES "${patched_dir}/${wrapper_entry}")
