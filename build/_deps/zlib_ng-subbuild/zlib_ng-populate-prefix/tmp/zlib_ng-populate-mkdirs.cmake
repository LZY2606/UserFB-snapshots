# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file LICENSE.rst or https://cmake.org/licensing for details.

cmake_minimum_required(VERSION ${CMAKE_VERSION}) # this file comes with cmake

# If CMAKE_DISABLE_SOURCE_CHANGES is set to true and the source directory is an
# existing directory in our source tree, calling file(MAKE_DIRECTORY) on it
# would cause a fatal error, even though it would be a no-op.
if(NOT EXISTS "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-src")
  file(MAKE_DIRECTORY "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-src")
endif()
file(MAKE_DIRECTORY
  "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-build"
  "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix"
  "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix/tmp"
  "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix/src/zlib_ng-populate-stamp"
  "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix/src"
  "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix/src/zlib_ng-populate-stamp"
)

set(configSubDirs )
foreach(subDir IN LISTS configSubDirs)
    file(MAKE_DIRECTORY "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix/src/zlib_ng-populate-stamp/${subDir}")
endforeach()
if(cfgdir)
  file(MAKE_DIRECTORY "/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo/build/_deps/zlib_ng-subbuild/zlib_ng-populate-prefix/src/zlib_ng-populate-stamp${cfgdir}") # cfgdir has leading slash
endif()
