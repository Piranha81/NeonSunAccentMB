# Fetches Catch2 v3 (for tests only) and exposes Catch2::Catch2WithMain.
include(FetchContent)

set(CATCH2_VERSION 3.7.1)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v${CATCH2_VERSION}
    GIT_SHALLOW    TRUE
)

set(CATCH_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(CATCH_BUILD_EXAMPLES  OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(Catch2)