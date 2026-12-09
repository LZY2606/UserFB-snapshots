cmake_minimum_required (VERSION 3.12)
project (Gist VERSION 1.0.7)

set (CMAKE_CXX_STANDARD 11)

option (BUILD_TESTS "Build tests" OFF)
option (BUILD_EXAMPLES "Build examples" ON)

add_subdirectory (src)

if (BUILD_EXAMPLES)
    add_subdirectory (examples)
endif (BUILD_EXAMPLES)

if (BUILD_TESTS)
    enable_testing()
    add_subdirectory (tests)
endif (BUILD_TESTS)

set (CMAKE_SUPPRESS_REGENERATION true)

