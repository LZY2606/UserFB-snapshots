# TagLib

[![Build Status](../../actions/workflows/build.yml/badge.svg)](../../actions)

### TagLib Audio Metadata Library

https://taglib.org/

TagLib is a library for reading and editing the metadata of several
popular audio formats. Currently it supports both ID3v1 and [ID3v2][]
for MP3 files, [Ogg Vorbis][] comments and ID3 tags
in [FLAC][], MPC, Speex, WavPack, TrueAudio, WAV, AIFF, MP4, APE,
and ASF files.

TagLib is distributed under the [GNU Lesser General Public License][]
(LGPL) and [Mozilla Public License][] (MPL). Essentially that means that
it may be used in proprietary applications, but if changes are made to
TagLib they must be contributed back to the project. Please review the
licenses if you are considering using TagLib in your project.

  [ID3v2]: https://id3.org/
  [Ogg Vorbis]: https://xiph.org/vorbis/
  [FLAC]: https://xiph.org/flac/
  [GNU Lesser General Public License]: https://www.gnu.org/licenses/lgpl.html
  [Mozilla Public License]: https://www.mozilla.org/MPL/MPL-1.1.html

## Selecting one track in a multiplexed Ogg file

An Ogg file may multiplex several logical streams: multiple Vorbis tracks
or a Vorbis stream together with an opaque bypass stream.  Besides the
original three-argument `TagLib::Vorbis::File` constructors (which keep
the historical single-stream behavior and do not pick a track inside a
multiplexed file), the Vorbis file API gained two four-argument
constructors that select one logical stream by its Ogg serial number:

```cpp
#include <vorbisfile.h>
#include <tbytevectorstream.h>

using namespace TagLib;

// File-name entry point.  The last argument is the Ogg serial of the
// logical Vorbis stream to edit.
Vorbis::File file("album.ogg",
                  /* readProperties = */ true,
                  AudioProperties::Average,
                  /* serial = */ 0x12345678u);

if(!file.isValid()) {
  // No Vorbis identification BOS page carries this serial number.
  return 1;
}

file.tag()->setArtist("Selected Track Artist");
file.tag()->setComment("A comment, possibly spanning many Ogg pages ...");

// save() validates the whole selected stream before writing; on failure
// it returns false and the original file bytes are left untouched.
if(!file.save())
  return 1;

// The same four-argument entry exists for an IOStream.  TagLib does not
// take ownership of the stream; the caller keeps it alive.
ByteVector image = /* ... file contents ... */ ByteVector();
ByteVectorStream stream(image);
Vorbis::File inMemory(&stream, true, AudioProperties::Average, serial);
```

Once a serial is selected, `packet()`, `tag()`, `firstPageHeader()`,
`lastPageHeader()`, `audioProperties()` and `save()` all operate on that
logical stream only.  Sample rate, channel count and duration come from
the selected stream's own identification header and its final granule
position (never from the physically last page of the file), and the
average bitrate counts only the selected stream's page bytes.

Pages belonging to every other serial are preserved byte for byte: their
contents, relative order and page sequence numbers are unchanged, and
interleaved foreign pages are never swallowed or renumbered.  On save the
selected stream's identification, setup and all audio packets are kept;
its audio pages retain their lacing tables, granule positions and
BOS/EOS/continued flags and are only patched for the page numbers and
checksums that may shift when the comment's page count changes.  The
replacement comment always stays before the setup packet, and all BOS
pages remain ahead of the other pages.

### Supported multiplexed page layout

The serial-selective implementation targets finite, readable, writable and
seekable Ogg files with this layout:

* Every stream's BOS page is clustered at the beginning of the file;
  serial numbers are unique and each stream numbers its pages
  continuously from `0` through its EOS page.
* The selected Vorbis stream's identification packet (`\x01vorbis`)
  occupies its BOS page alone.
* The comment and setup packets may span multiple pages and may share a
  page.  The setup packet ends exactly at the end of its page (its last
  lacing value terminates the packet) and the first audio page is the
  next page of the selected stream.  Pages on which one of the three
  header packets completes carry granule position `0`; pages on which a
  header packet is unfinished carry `-1`.
* Audio packets may continue across pages and audio pages may carry
  granule position `-1`.
* Pages of other streams may be interleaved arbitrarily between the
  selected stream's pages.

Page indexing reads only page headers and segment tables; page and packet
bodies are read in blocks, and the rewrite moves surrounding audio and
foreign page data through block copies rather than caching the whole
file.  Comment lengths that cross multiples of 255 in the lacing table
and the 65025-byte per-page segment limit are terminated correctly.
Saving can be repeated on the same `File` object (for example short
comment, then a comment longer than two pages, then shortened again) and
the result reopens consistently.

Before the first write, `save()` checks the selected stream for
continuous page numbers, correct BOS/EOS placement, agreement between
continued flags and lacing termination, a complete final packet (no
residual packet on the EOS page), the Vorbis identification BOS and the
header-to-first-audio page boundary.  A gap in page numbers, a
continuation contradiction, a missing EOS flag, a residual packet or a
missing page boundary makes `save()` return false without modifying the
file.  Chained serial reuse, non-seekable streams and rollback after a
lower-level write failure are outside the supported scope.

