cmake_minimum_required(VERSION 3.5)
project(libfvad VERSION 1.0.1 LANGUAGES C)

option(ENABLE_EXAMPLES "build the fvadwav example program; requires libsndfile" OFF)

include_directories(include)
add_subdirectory(src)
option(ENABLE_TOOLS "build the levelsweep diagnostic tool" ON)
if(${ENABLE_TOOLS})
    add_executable(levelsweep tools/levelsweep.c)
    target_link_libraries(levelsweep fvad)
endif()

if(${ENABLE_EXAMPLES})
    add_subdirectory(examples)
endif()

install(DIRECTORY include DESTINATION .)
