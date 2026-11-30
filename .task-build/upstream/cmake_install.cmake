# Install script for directory: /Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo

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

if(NOT CMAKE_INSTALL_LOCAL_ONLY)
  # Include the install script for the subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/src/cmake_install.cmake")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/liblibnurbs.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/liblibnurbs.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/liblibnurbs.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/liblibnurbs.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/libnurbs.hpp")
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Algorithm" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Algorithm/DegreeAlgo.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Algorithm/KnotRemoval.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Algorithm/MathUtils.hpp"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Basis" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Basis/BSplineBasis.hpp")
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Core" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Core/BoundingBox.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Core/Grid.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Core/KnotVector.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Core/Typedefs.hpp"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Curve" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Curve/Curve.hpp")
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Geometry" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Geometry/GeomRect.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Geometry/GeomSegment.hpp"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Surface" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Surface/Surface.hpp"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Surface/SurfaceFit.hpp"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/libnurbs/Utils" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/include/libnurbs/Utils/Serialization.hpp")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/cmake/libnurbs/libnurbsTargets.cmake")
    file(DIFFERENT _cmake_export_file_changed FILES
         "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/cmake/libnurbs/libnurbsTargets.cmake"
         "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/CMakeFiles/Export/e5786937f24b7ea694facbb118237b84/libnurbsTargets.cmake")
    if(_cmake_export_file_changed)
      file(GLOB _cmake_old_config_files "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/cmake/libnurbs/libnurbsTargets-*.cmake")
      if(_cmake_old_config_files)
        string(REPLACE ";" ", " _cmake_old_config_files_text "${_cmake_old_config_files}")
        message(STATUS "Old export file \"$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/cmake/libnurbs/libnurbsTargets.cmake\" will be replaced.  Removing files [${_cmake_old_config_files_text}].")
        unset(_cmake_old_config_files_text)
        file(REMOVE ${_cmake_old_config_files})
      endif()
      unset(_cmake_old_config_files)
    endif()
    unset(_cmake_export_file_changed)
  endif()
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/cmake/libnurbs" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/CMakeFiles/Export/e5786937f24b7ea694facbb118237b84/libnurbsTargets.cmake")
  if(CMAKE_INSTALL_CONFIG_NAME MATCHES "^([Rr][Ee][Ll][Ee][Aa][Ss][Ee])$")
    file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/cmake/libnurbs" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/CMakeFiles/Export/e5786937f24b7ea694facbb118237b84/libnurbsTargets-release.cmake")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/cmake/libnurbs" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/libnurbsConfig.cmake"
    "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/libnurbsConfigVersion.cmake"
    )
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/V3015/attempts/20261130T222900789701Z/repo/.task-build/upstream/install_local_manifest.txt"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
