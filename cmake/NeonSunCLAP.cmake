# Keep the wrapper and its two CLAP gitlinks pinned to exact upstream snapshots.
include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
set(CLAP_JUCE_ROOT "" CACHE PATH "Local pinned clap-juce-extensions with its CLAP dependencies")
set(CLAP_EXTENSION_SHA256 "" CACHE STRING "Verified clap-juce-extensions archive SHA-256")
set(CLAP_CORE_SHA256 "" CACHE STRING "Verified CLAP archive SHA-256")
set(CLAP_HELPERS_SHA256 "" CACHE STRING "Verified CLAP helpers archive SHA-256")

foreach(key IN ITEMS CLAP_EXTENSION_SHA256 CLAP_CORE_SHA256 CLAP_HELPERS_SHA256)
    if(NOT ${key})
        set(${key} "$ENV{${key}}")
    endif()
endforeach()

function(neonsun_clap_archive name repository commit checksum dest)
    string(LENGTH "${checksum}" digest_length)
    if(NOT digest_length EQUAL 64 OR NOT checksum MATCHES "^[0-9a-fA-F]+$")
        message(FATAL_ERROR
            "Provide CLAP_JUCE_ROOT with the three pinned sources, or set the three "
            "CLAP_*_SHA256 values (see docs/BUILD.md). Missing checksum for ${repository}.")
    endif()
    FetchContent_Declare(${name}
        URL "https://github.com/free-audio/${repository}/archive/${commit}.tar.gz"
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
        9fbefae3d9c3d130aafb558c1ec15427a4bd24be "${CLAP_EXTENSION_SHA256}" "${neonsun_clap_source}")
    neonsun_clap_archive(neonsun_clap_core clap
        29ffcc273be7c7c651f6c9953b99e69700e2387a "${CLAP_CORE_SHA256}" "${neonsun_clap_source}/clap-libs/clap")
    neonsun_clap_archive(neonsun_clap_helpers clap-helpers
        a61bcdf0ecc2c8db1e80bfe8bf9cb7e8d9fd2bbc "${CLAP_HELPERS_SHA256}" "${neonsun_clap_source}/clap-libs/clap-helpers")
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
