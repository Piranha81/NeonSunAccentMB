include(CheckCXXSourceCompiles)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(arches ${CMAKE_OSX_ARCHITECTURES})
    list(SORT arches)
    if(NOT arches STREQUAL "arm64;x86_64" OR CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 12.0)
        message(FATAL_ERROR "Use a macOS Universal build with deployment target 12.0 or later.")
    endif()
    set(neonsun_platform macOS)
    set(plugin_formats VST3 AU)
elseif(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    check_cxx_source_compiles("
        #if defined(_M_ARM64EC) || (!defined(_M_X64) && !defined(__x86_64__))
        #error This target must be x86-64.
        #endif
        static_assert(sizeof(void*) == 8);
        int main() {}
    " NEONSUN_TARGET_X64)
    if(NOT NEONSUN_TARGET_X64)
        message(FATAL_ERROR "Use a native x86-64 compiler and, for Visual Studio, pass -A x64.")
    endif()
    if(WIN32)
        set(neonsun_platform Windows)
        set(plugin_formats VST3)
    else()
        set(neonsun_platform Linux)
        set(plugin_formats VST3 LV2)
    endif()
else()
    message(FATAL_ERROR "Supported systems are Windows, macOS and Linux.")
endif()

option(NEONSUN_BUILD_CLAP "Build the CLAP plug-in" ON)
option(NEONSUN_DEV_STANDALONE "Build the local GUI development wrapper" OFF)
if(NEONSUN_DEV_STANDALONE)
    list(APPEND plugin_formats Standalone)
    set(neonsun_standalone true)
else()
    set(neonsun_standalone false)
endif()

set(neonsun_juce_definitions
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
)
