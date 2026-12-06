# Install script for directory: /Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader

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
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/.task-build/mx/lib/libMaterialXGenShader.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libMaterialXGenShader.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libMaterialXGenShader.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libMaterialXGenShader.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/MaterialXGenShader" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ColorManagementSystem.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/DefaultColorManagementSystem.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Exception.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Export.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Factory.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/GenContext.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/GenOptions.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/GenUserData.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/HwShaderGenerator.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Library.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/OcioColorManagementSystem.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Shader.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderGenerator.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderGraph.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderGraphRefactor.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderNode.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderNodeImpl.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderStage.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/ShaderTranslator.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Syntax.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/TypeDesc.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/UnitSystem.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Util.h"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/MaterialXGenShader/Nodes" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Nodes/CompoundNode.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Nodes/MaterialNode.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Nodes/OcioNode.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/source/MaterialXGenShader/Nodes/SourceCodeNode.h"
    )
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo/.task-build/mx/source/MaterialXGenShader/install_local_manifest.txt"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
