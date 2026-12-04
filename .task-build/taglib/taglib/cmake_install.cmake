# Install script for directory: /Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib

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
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/lib" TYPE STATIC_LIBRARY FILES "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/.task-build/taglib/taglib/libtag.a")
  if(EXISTS "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libtag.a" AND
     NOT IS_SYMLINK "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libtag.a")
    execute_process(COMMAND "/usr/bin/ranlib" "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib/libtag.a")
  endif()
endif()

if(CMAKE_INSTALL_COMPONENT STREQUAL "Unspecified" OR NOT CMAKE_INSTALL_COMPONENT)
  file(INSTALL DESTINATION "${CMAKE_INSTALL_PREFIX}/include/taglib" TYPE FILE FILES
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/tag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/fileref.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/audioproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/taglib_export.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/.task-build/taglib/taglib/../taglib_config.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/taglib.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tstring.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tlist.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tlist.tcc"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tstringlist.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tbytevector.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tbytevectorlist.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tbytevectorstream.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tiostream.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tfilestream.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tmap.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tmap.tcc"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tpropertymap.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/trefcounter.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/toolkit/tdebuglistener.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/mpegfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/mpegproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/mpegheader.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/xingheader.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v1/id3v1tag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v1/id3v1genres.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2extendedheader.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2frame.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2header.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2synchdata.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2footer.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2framefactory.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/id3v2tag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/attachedpictureframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/commentsframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/eventtimingcodesframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/generalencapsulatedobjectframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/ownershipframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/popularimeterframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/privateframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/relativevolumeframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/synchronizedlyricsframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/textidentificationframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/uniquefileidentifierframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/unknownframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/unsynchronizedlyricsframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/urllinkframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/chapterframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/tableofcontentsframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpeg/id3v2/frames/podcastframe.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/oggfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/oggpage.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/oggpageheader.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/xiphcomment.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/vorbis/vorbisfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/vorbis/vorbisproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/flac/oggflacfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/speex/speexfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/speex/speexproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/opus/opusfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ogg/opus/opusproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/flac/flacfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/flac/flacpicture.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/flac/flacproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/flac/flacmetadatablock.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ape/apefile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ape/apeproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ape/apetag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ape/apefooter.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/ape/apeitem.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpc/mpcfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mpc/mpcproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/wavpack/wavpackfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/wavpack/wavpackproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/trueaudio/trueaudiofile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/trueaudio/trueaudioproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/riff/rifffile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/riff/aiff/aifffile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/riff/aiff/aiffproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/riff/wav/wavfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/riff/wav/wavproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/riff/wav/infotag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/asf/asffile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/asf/asfproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/asf/asftag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/asf/asfattribute.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/asf/asfpicture.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mp4/mp4file.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mp4/mp4atom.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mp4/mp4tag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mp4/mp4item.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mp4/mp4properties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mp4/mp4coverart.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mod/modfilebase.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mod/modfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mod/modtag.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/mod/modproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/it/itfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/it/itproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/s3m/s3mfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/s3m/s3mproperties.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/xm/xmfile.h"
    "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/taglib/xm/xmproperties.h"
    )
endif()

string(REPLACE ";" "\n" CMAKE_INSTALL_MANIFEST_CONTENT
       "${CMAKE_INSTALL_MANIFEST_FILES}")
if(CMAKE_INSTALL_LOCAL_ONLY)
  file(WRITE "/Users/lzy/pro/UserFB/workspace/RE20261125BZ02191/attempts/20261204T160019572140Z/repo/.task-build/taglib/taglib/install_local_manifest.txt"
     "${CMAKE_INSTALL_MANIFEST_CONTENT}")
endif()
