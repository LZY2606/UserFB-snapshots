# Install script for directory: /Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo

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
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/build/libranger.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libranger.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libranger.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libranger.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/ranger" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Forest/Forest.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Forest/ForestClassification.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Forest/ForestProbability.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Forest/ForestRegression.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Forest/ForestSurvival.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Tree/Tree.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Tree/TreeClassification.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Tree/TreeProbability.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Tree/TreeRegression.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/Tree/TreeSurvival.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/getopt/getopt.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/globals.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/utility/ArgumentHandler.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/utility/Data.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/utility/DataChar.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/utility/DataDouble.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/utility/DataFloat.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/utility/utility.h"
    "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/src/version.h"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/bin" TYPE EXECUTABLE FILES "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/build/ranger")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin/ranger" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin/ranger")
    if(CMAKE_INSTALL_DO_STRIP)
      execute_process(COMMAND "/usr/bin/strip" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/bin/ranger")
    endif()
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  include("/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/build/CMakeFiles/ranger-cli.dir/install-cxx-module-bmi-Release.cmake" OPTIONAL)
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/build/install_local_manifest.txt"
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
  file(WRITE "/Users/lzy/pro/UserFB/workspace/C01022/attempts/20261209T232939206761Z/repo/build/${CMAKE_INSTALL_MANIFEST}"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
