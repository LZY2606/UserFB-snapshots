cmake_minimum_required(VERSION 3.10)
project(emu76489 C)

if(MSVC)
  set(CMAKE_C_FLAGS "/Ox /W3 /wd4996")
else()
  set(CMAKE_C_FLAGS "-O3 -Wall")
endif()

# Legacy streaming engine plus the cycle-timed integral renderer.
# sng_regs.h is a header-only shared register decoder.
add_library(emu76489 STATIC emu76489.c sng_timed.c)
target_include_directories(emu76489 PUBLIC .)

# Offline WAV example for the timed digital model.
add_executable(timed_wav_demo examples/timed_wav_demo.c)
target_link_libraries(timed_wav_demo PRIVATE emu76489)
