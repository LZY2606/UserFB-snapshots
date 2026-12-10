# Install script for directory: /Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo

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
    set(CMAKE_INSTALL_CONFIG_NAME "Debug")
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

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  # Include the install script for the subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-build/cmake_install.cmake")
endif()

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  # Include the install script for the subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/plugins/cmake_install.cmake")
endif()

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  # Include the install script for the subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/cmake_install.cmake")
endif()

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  # Include the install script for the subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/tests/cmake_install.cmake")
endif()

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  # Include the install script for the subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/compat/cmake_install.cmake")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "DEV" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2.h")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "DEV" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/b2nd.h")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "DEV" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/blosc2" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2/blosc2-export.h"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2/blosc2-common.h"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2/blosc2-stdio.h"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "DEV" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/blosc2" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2/filters-registry.h"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2/codecs-registry.h"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/include/blosc2/tuners-registry.h"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "LIB" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE SHARED_LIBRARY FILES
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.3.9.2.dylib"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.10.dylib"
    )
  foreach(file
      "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.3.9.2.dylib"
      "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.10.dylib"
      )
    if(EXISTS "${file}" AND
       NOT IS_SYMLINK "${file}")
      if(CMAKE_INSTALL_DO_STRIP)
        execute_process(COMMAND "/usr/bin/strip" -x "${file}")
      endif()
    endif()
  endforeach()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "LIB" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE SHARED_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.dylib")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "DEV" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE SHARED_LIBRARY FILES
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.3.9.2.dylib"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.10.dylib"
    )
  foreach(file
      "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.3.9.2.dylib"
      "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.10.dylib"
      )
    if(EXISTS "${file}" AND
       NOT IS_SYMLINK "${file}")
      if(CMAKE_INSTALL_DO_STRIP)
        execute_process(COMMAND "/usr/bin/strip" -x "${file}")
      endif()
    endif()
  endforeach()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE SHARED_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.dylib")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc/libblosc2.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libblosc2.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2/Blosc2Targets.cmake")
    file(DIFFERENT _cmake_export_file_changed FILES
         "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2/Blosc2Targets.cmake"
         "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/CMakeFiles/Export/73c5a55eda109bafcaaeefdaa80e01d9/Blosc2Targets.cmake")
    if(_cmake_export_file_changed)
      file(GLOB _cmake_old_config_files "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2/Blosc2Targets-*.cmake")
      if(_cmake_old_config_files)
        string(REPLACE ";" ", " _cmake_old_config_files_text "${_cmake_old_config_files}")
        message(STATUS "Old export file \"$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2/Blosc2Targets.cmake\" will be replaced.  Removing files [${_cmake_old_config_files_text}].")
        unset(_cmake_old_config_files_text)
        file(REMOVE ${_cmake_old_config_files})
      endif()
      unset(_cmake_old_config_files)
    endif()
    unset(_cmake_export_file_changed)
  endif()
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/CMakeFiles/Export/73c5a55eda109bafcaaeefdaa80e01d9/Blosc2Targets.cmake")
  if(CMAKE_INSTALL_CONFIG_NAME MATCHES "^([Dd][Ee][Bb][Uu][Gg])$")
    file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/CMakeFiles/Export/73c5a55eda109bafcaaeefdaa80e01d9/Blosc2Targets-debug.cmake")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/Blosc2Config.cmake"
    "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/Blosc2ConfigVersion.cmake"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/cmake/Blosc2/Modules" TYPE DIRECTORY FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/cmake/")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "DEV" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/pkgconfig" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/blosc2.pc")
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/install_local_manifest.txt"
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
  file(WRITE "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/${CMAKE_INSTALL_MANIFEST}"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
