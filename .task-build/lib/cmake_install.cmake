# Install script for directory: /Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo

# Set the install prefix
if(NOT DEFINED CMAKE_INSTALL_PREFIX)
  set(CMAKE_INSTALL_PREFIX "/usr/local")
endif()
string(REGEX REPLACE "/$" "" CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")

# Set the install configuration name.
if(NOT DEFINED CMAKE_INSTALL_CONFIG_NAME)
  if(BUILD_TYPE)
    string(REGEX REPLACE "^[^A-Za-z0-9_]+" ""
           CMAKE_INSTALL_CONFIG_NAME "${BUILD_TYPE}")
  else()
    set(CMAKE_INSTALL_CONFIG_NAME "Release")
  endif()
  message(STATUS "Install configuration: \"${CMAKE_INSTALL_CONFIG_NAME}\"")
endif()

# Set the component getting installed.
if(NOT CMAKE_INSTALL_COMPONENT)
  if(COMPONENT)
    message(STATUS "Install component: \"${COMPONENT}\"")
    set(CMAKE_INSTALL_COMPONENT "${COMPONENT}")
  else()
    set(CMAKE_INSTALL_COMPONENT)
  endif()
endif()

# Is this installation the result of a crosscompile?
if(NOT DEFINED CMAKE_CROSSCOMPILING)
  set(CMAKE_CROSSCOMPILING "FALSE")
endif()

# Set path to fallback-tool for dependency-resolution.
if(NOT DEFINED CMAKE_OBJDUMP)
  set(CMAKE_OBJDUMP "/usr/bin/objdump")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/.task-build/lib/libfluidlite.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libfluidlite.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libfluidlite.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libfluidlite.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidlite.h")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/fluidsynth" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/types.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/settings.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/synth.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/sfont.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/ramsfont.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/log.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/misc.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/mod.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/gen.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/voice.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/include/fluidsynth/version.h"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/pkgconfig" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/.task-build/lib/fluidlite.pc")
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/.task-build/lib/install_local_manifest.txt"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
if(CMAKE_INSTALL_COMPONENT)
  if(CMAKE_INSTALL_COMPONENT MATCHES "^[a-zA-Z0-9_.+-]+$")
    set(CMAKE_INSTALL_MANIFEST "install_manifest_${CMAKE_INSTALL_COMPONENT}.txt")
  else()
    string(MD5 CMAKE_INST_COMP_HASH "${CMAKE_INSTALL_COMPONENT}")
    set(CMAKE_INSTALL_MANIFEST "install_manifest_${CMAKE_INST_COMP_HASH}.txt")
    unset(CMAKE_INST_COMP_HASH)
  endif()
else()
  set(CMAKE_INSTALL_MANIFEST "install_manifest.txt")
endif()

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/RE20261207Z20074/attempts/20261206T160629663741Z/repo/.task-build/lib/${CMAKE_INSTALL_MANIFEST}"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
