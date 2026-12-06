# Install script for directory: /Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore

# Set the install prefix
if(NOT DEFINED CMAKE_INSTALL_PREFIX)
  set(CMAKE_INSTALL_PREFIX "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/.task-build/mx/installed")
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
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/.task-build/mx/lib/libMaterialXCore.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libMaterialXCore.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libMaterialXCore.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libMaterialXCore.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/MaterialXCore" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/.task-build/mx/source/MaterialXCore/Generated.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Definition.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Document.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Element.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Exception.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Export.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Geom.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Interface.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Library.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Look.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Material.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Node.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Property.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Traversal.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Types.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Unit.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Util.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Value.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXCore/Variant.h"
    )
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/.task-build/mx/source/MaterialXCore/install_local_manifest.txt"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
