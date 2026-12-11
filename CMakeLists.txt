cmake_minimum_required(VERSION 3.10)
project(jet_projection CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

file(GLOB JET_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/jet/*.cpp)
add_library(jet STATIC ${JET_SOURCES})
target_include_directories(jet PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src/jet
  ${CMAKE_CURRENT_SOURCE_DIR}/src/jet/3rdparty)
# constants.h uses ssize_t without including <sys/types.h>
target_compile_options(jet PUBLIC -include sys/types.h)

add_executable(projection_demo apps/projection_demo/main.cpp)
target_link_libraries(projection_demo jet)
