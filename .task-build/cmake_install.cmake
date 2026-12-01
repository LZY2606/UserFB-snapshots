# Install script for directory: /Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo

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
    set(CMAKE_INSTALL_CONFIG_NAME "")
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
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/.task-build/libspatialaudio.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libspatialaudio.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libspatialaudio.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libspatialaudio.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/spatialaudio" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/RendererMetadata.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/Renderer.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicAllRAD.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicBase.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicBinauralizer.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/InputTimeConvolver.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicCommons.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicDecoder.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicEncoderDist.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicEncoder.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicMicrophone.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicProcessor.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicRotator.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/Ambisonics.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicShelfFilters.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicOptimFilters.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicSource.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicSpeaker.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/AmbisonicZoomer.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/BFormat.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/Coordinates.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/Decorrelator.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/GainInterp.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/LoudspeakerLayouts.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/PointSourcePannerGainCalc.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/RegionHandlers.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/Screen.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/ScreenCommon.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/SpeakersBinauralizer.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/Tools.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/ObjectPanner.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/SpatialaudioAPI.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/SpatialaudioVersion.h"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/spatialaudio/adm" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/Conversions.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/MappingRules.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/CartesianLoudspeakerLayouts.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/DirectSpeakersGainCalc.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/AllocentricPannerGainCalc.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/AllocentricExtent.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/GainCalculator.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/adm/PolarExtent.h"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/spatialaudio/dsp" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/dsp/IIRFilter.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/dsp/LinkwitzRileyIIR.h"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/spatialaudio/hrtf" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/hrtf/hrtf.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/hrtf/mit_hrtf.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/hrtf/sofa_hrtf.h"
    )
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/spatialaudio/kiss_fft" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/kiss_fft/kiss_fft.h"
    "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/include/kiss_fft/kiss_fftr.h"
    )
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/spatialaudio" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/.task-build/include/SpatialaudioConfig.h")
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib/pkgconfig" TYPE FILE FILES "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/.task-build/spatialaudio.pc")
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/.task-build/install_local_manifest.txt"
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
  file(WRITE "/Users/lzy/pro/UserFB/workspace/V3002/attempts/20261130T222249817620Z/repo/.task-build/${CMAKE_INSTALL_MANIFEST}"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
