// Upload preview check: parse a MIDI file, re-serialize it, render the
// binasc text preview, then compile the preview back to binary and compare.
//
// Usage: midipreview <file.mid> [preview.txt]
// Exit:  0 ok, 1 preview does not round-trip, 3 file rejected by reader.

#include "MidiFile.h"
#include "Binasc.h"

#include <fstream>
#include <iostream>
#include <sstream>

using namespace smf;

int main(int argc, char** argv) {
	if (argc < 2) {
		std::cerr << "usage: midipreview <file.mid> [preview.txt]" << std::endl;
		return 2;
	}
	MidiFile midifile;
	if (!midifile.read(argv[1])) {
		std::cout << "rejected" << std::endl;
		return 3;
	}
	std::stringstream canonical;
	midifile.write(canonical);
	std::stringstream preview;
	midifile.writeBinascWithComments(preview);
	if (argc > 2) {
		std::ofstream out(argv[2]);
		out << preview.str();
	}
	std::stringstream compiled;
	Binasc binasc;
	preview.seekg(0);
	binasc.writeToBinary(compiled, preview);
	bool same = compiled.str() == canonical.str();
	std::cout << "tracks=" << midifile.getTrackCount()
	          << " preview_bytes=" << preview.str().size()
	          << " roundtrip=" << (same ? "ok" : "MISMATCH") << std::endl;
	return same ? 0 : 1;
}
