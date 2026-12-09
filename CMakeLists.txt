cmake_minimum_required(VERSION 3.16)

project(tinf C)

include(CheckCCompilerFlag)

# Take a list of compiler flags and add those which the compiler accepts to
# the COMPILE_OPTIONS directory property
function(add_valid_c_compile_options)
  foreach(flag IN LISTS ARGN)
    string(REGEX REPLACE "[^a-zA-Z0-9]+" "_" flag_var "CFLAG_${flag}")
    check_c_compiler_flag("${flag}" ${flag_var})
    if(${flag_var})
      add_compile_options("${flag}")
    endif()
  endforeach()
endfunction()

if(MSVC)
  add_valid_c_compile_options(/W3)
else()
  add_valid_c_compile_options(-Wall -Wextra -pedantic)
endif()

#
# tinf
#
add_library(tinf
  src/adler32.c
  src/crc32.c
  src/tinfgzip.c
  src/tinflate.c
  src/tinfzlib.c
  src/tinf.h
)
target_include_directories(tinf PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/src>)

#
# tgunzip
#
add_executable(tgunzip examples/tgunzip/tgunzip.c)
target_link_libraries(tgunzip PRIVATE tinf)
if(MSVC)
  target_compile_definitions(tgunzip PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
