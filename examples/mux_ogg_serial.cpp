/***************************************************************************
 * examples/mux_ogg_serial.cpp
 *
 * Demonstrates selecting and editing one logical Vorbis stream inside a
 * multiplexed Ogg file with the four-argument TagLib::Vorbis::File
 * constructor (file name entry point).
 *
 * Usage:
 *   mux_ogg_serial <file.ogg> <serial> [artist]
 *
 * The serial may be given as a decimal number or as 0x-prefixed hexadecimal
 * (for example the serial printed by an Ogg page inspector).  Without an artist
 * argument the selected stream is opened and its tag, audio properties and
 * first/last page headers are printed.  With an artist argument the ARTIST
 * comment of the selected stream is set and the file is saved in place; the
 * rewrite only changes the selected logical stream and preserves every page
 * belonging to other serials byte for byte.
 *
 * The same four-argument overload exists for TagLib::IOStream (for example
 * TagLib::ByteVectorStream); see README.md for the supported page layout.
 ***************************************************************************/

#include <iostream>
#include <cstdlib>
#include <string>

#include <vorbisfile.h>
#include <oggpageheader.h>
#include <tstring.h>

using namespace TagLib;

static unsigned int parseSerial(const char *text)
{
  std::string s(text);
  if(s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    return static_cast<unsigned int>(std::strtoul(s.c_str() + 2, 0, 16));
  return static_cast<unsigned int>(std::strtoul(s.c_str(), 0, 10));
}

int main(int argc, char **argv)
{
  if(argc < 3) {
    std::cerr << "usage: " << argv[0] << " <file.ogg> <serial> [artist]\n";
    return 2;
  }

  const char *path = argv[1];
  const unsigned int serial = parseSerial(argv[2]);

  // Four-argument entry point: (file name, read properties, read style,
  // selected Ogg serial).  The legacy three-argument constructor keeps the
  // original single-stream behavior.
  Vorbis::File file(path, true, AudioProperties::Average, serial);

  if(!file.isValid()) {
    std::cerr << "No Vorbis identification BOS page for serial 0x"
              << std::hex << serial << std::dec << " in " << path << '\n';
    return 1;
  }

  const Vorbis::Properties *properties = file.audioProperties();
  const Ogg::PageHeader *first = file.firstPageHeader();
  const Ogg::PageHeader *last = file.lastPageHeader();

  const unsigned int selectedSerial =
      last ? last->streamSerialNumber() : serial;
  std::cout << "selected serial: 0x" << std::hex << selectedSerial
            << std::dec << '\n';

  if(properties) {
    std::cout << "sample rate: " << properties->sampleRate() << " Hz\n"
              << "channels: " << properties->channels() << '\n'
              << "duration: " << properties->lengthInMilliseconds() << " ms\n"
              << "average bitrate: " << properties->bitrate() << " kb/s\n";
  }

  if(first && last) {
    std::cout << "first page: sequence=" << first->pageSequenceNumber()
              << " granule=" << first->absoluteGranularPosition() << '\n';
    std::cout << "last page:  sequence=" << last->pageSequenceNumber()
              << " granule=" << last->absoluteGranularPosition()
              << (last->lastPageOfStream() ? " EOS" : "") << '\n';
  }

  if(file.tag())
    std::cout << "artist: " << file.tag()->artist() << '\n';

  if(argc >= 4) {
    file.tag()->setArtist(String(argv[3], String::UTF8));

    // save() validates the selected stream's page structure before writing;
    // a rejected stream makes save() return false with the file unchanged.
    if(!file.save()) {
      std::cerr << "save failed for serial 0x" << std::hex << serial
                << std::dec << "; the file was left unchanged\n";
      return 1;
    }

    std::cout << "saved ARTIST=" << argv[3]
              << " on serial 0x" << std::hex << serial << std::dec << '\n';
  }

  return 0;
}
