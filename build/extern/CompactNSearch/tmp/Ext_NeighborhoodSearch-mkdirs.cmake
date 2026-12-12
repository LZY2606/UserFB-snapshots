# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file LICENSE.rst or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION ${CMAKE_VERSION}) # this file comes with cmake

# If CMAKE_DISABLE_SOURCE_CHANGES is set to true and the source directory is an
# existing directory in our source tree, calling file(MAKE_DIRECTORY) on it
# would cause a fatal error, even though it would be a no-op.
if(NOT EXISTS "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/extern/CompactNSearch")
  file(MAKE_DIRECTORY "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/extern/CompactNSearch")
endif()
file(MAKE_DIRECTORY
  "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/src/Ext_NeighborhoodSearch-build"
  "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/install/NeighborhoodSearch"
  "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/tmp"
  "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/src/Ext_NeighborhoodSearch-stamp"
  "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/src"
  "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/src/Ext_NeighborhoodSearch-stamp"
)

set(configSubDirs )
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/src/Ext_NeighborhoodSearch-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "/Users/lzy/pro/UserFB/workspace/E01009/attempts/20261211T225113922888Z/repo/build/extern/CompactNSearch/src/Ext_NeighborhoodSearch-stamp${cfgdir}") # cfgdir has leading slash
endif()
