# Install script for directory: /Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo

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
  # Include the install script for each subdirectory.
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/zlib/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/partio/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/md5/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/tinyexpr/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/glfw/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/imgui/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/nfd/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/SPlisHSPlasH/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/Utilities/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/Tools/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/Simulator/cmake_install.cmake")
  include("/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/Tests/cmake_install.cmake")

endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/install_local_manifest.txt"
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
  file(WRITE "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/${CMAKE_INSTALL_MANIFEST}"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
