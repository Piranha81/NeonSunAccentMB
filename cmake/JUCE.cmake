# Locates JUCE and provides the `juce_add_plugin` command.
#
# Search order:
#   1. JUKE_ROOT / JUCE_ROOT environment variable
#   2. JUCE_DIR environment variable
#   3. <project-root>/JUCE  (git submodule or manual install)
#   4. A sibling checkout (<project-root>/../*/JUCE) — handy for shared CI/agent
#      setups that already have JUCE on disk.
#   5. find_package(JUCE CONFIG)  (system-wide install)
#
# After this file is included the JUCE:: targets and juce_add_plugin are
# available.
if(TARGET juce::juce_recommended_plugin_flags)
    return()
endif()

foreach(hint IN ITEMS
        "$ENV{JUCE_ROOT}"
        "$ENV{JUCE_DIR}"
        "${CMAKE_SOURCE_DIR}/JUCE")
    if(EXISTS "${hint}/CMakeLists.txt" AND EXISTS "${hint}/modules")
        set(JUCE_ROOT "${hint}")
        break()
    endif()
endforeach()

if(NOT JUCE_ROOT)
    # Sibling checkout fallback (e.g. a shared JUCE install beside monorepos).
    file(GLOB _siblings "${CMAKE_SOURCE_DIR}/../*/JUCE")
    foreach(candidate IN LISTS _siblings)
        if(EXISTS "${candidate}/CMakeLists.txt" AND EXISTS "${candidate}/modules")
            set(JUCE_ROOT "${candidate}")
            break()
        endif()
    endforeach()
endif()

if(JUCE_ROOT)
    # Add JUCE as a subdirectory; its CMakeLists defines the JUCE:: targets
    # and helper functions but only compiles what we actually link.
    add_subdirectory("${JUCE_ROOT}" "${CMAKE_BINARY_DIR}/JUCE")
else()
    find_package(JUCE CONFIG QUIET)
    if(NOT JUCE_FOUND)
        message(FATAL_ERROR
            "JUCE not found.\n"
            "  - Clone JUCE into ${CMAKE_SOURCE_DIR}/JUCE:\n"
            "      git clone --branch 8.0.13 https://github.com/juce-framework/JUCE.git\n"
            "  - Or set the JUCE_ROOT or JUCE_DIR environment variable.")
    endif()
endif()