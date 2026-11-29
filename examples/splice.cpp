/*
	Audio File Library

	Copyright (C) 2024, Audio File Library contributors

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 2 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License along
	with this program; if not, write to the Free Software Foundation, Inc.,
	51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

/*
	splice.cpp

	C++ example of in-place AIFF editing with afSpliceFrames().

	The splice input is always the file's native big-endian
	interleaved PCM, while reads may still use an arbitrary virtual
	sample format.  Markers and instrument loops are preserved and
	remapped automatically.
*/

#include <audiofile.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

namespace
{

std::string temporaryPath()
{
	const char *dir = std::getenv("TMPDIR");
	std::string path = (dir && *dir) ? std::string(dir) : std::string("/tmp");
	path += "/aiff-splice-cxx-XXXXXX";
	std::vector<char> buffer(path.begin(), path.end());
	buffer.push_back('\0');
	int fd = mkstemp(buffer.data());
	if (fd >= 0)
		close(fd);
	return std::string(buffer.data());
}

void appendBE16(std::vector<uint8_t> &bytes, int16_t sample)
{
	uint16_t u = static_cast<uint16_t>(sample);
	bytes.push_back(static_cast<uint8_t>(u >> 8));
	bytes.push_back(static_cast<uint8_t>(u));
}

} // namespace

int main()
{
	std::string path = temporaryPath();

	// Build a stereo, 16-bit AIFF file with four frames.
	AFfilesetup setup = afNewFileSetup();
	afInitFileFormat(setup, AF_FILE_AIFF);
	afInitChannels(setup, AF_DEFAULT_TRACK, 2);
	afInitSampleFormat(setup, AF_DEFAULT_TRACK, AF_SAMPFMT_TWOSCOMP, 16);
	afInitRate(setup, AF_DEFAULT_TRACK, 44100.0);

	AFfilehandle writer = afOpenFile(path.c_str(), "w", setup);
	afFreeFileSetup(setup);
	if (!writer)
	{
		std::fprintf(stderr, "could not create '%s'\n", path.c_str());
		return EXIT_FAILURE;
	}

	int16_t original[4][2] =
	{
		{ 100, -100 }, { 200, -200 },
		{ 300, -300 }, { 400, -400 }
	};
	afWriteFrames(writer, AF_DEFAULT_TRACK, original, 4);
	afCloseFile(writer);

	// Open the existing file for in-place editing.
	AFfilehandle file = afOpenFile(path.c_str(), "r+", NULL);
	if (!file)
	{
		std::fprintf(stderr, "edit open was rejected for '%s'\n",
			path.c_str());
		unlink(path.c_str());
		return EXIT_FAILURE;
	}

	// Reads use a wider virtual format; splice input stays native.
	afSetVirtualSampleFormat(file, AF_DEFAULT_TRACK,
		AF_SAMPFMT_TWOSCOMP, 32);

	// One stereo frame of native big-endian interleaved PCM.
	std::vector<uint8_t> insertPCM;
	appendBE16(insertPCM, 250);
	appendBE16(insertPCM, -250);

	if (afSpliceFrames(file, AF_DEFAULT_TRACK, 2, 0,
			insertPCM.data(), 1) != 0)
	{
		std::fprintf(stderr, "insertion failed\n");
		afCloseFile(file);
		unlink(path.c_str());
		return EXIT_FAILURE;
	}

	AFframecount frameCount = afGetFrameCount(file, AF_DEFAULT_TRACK);
	std::printf("frames after insertion: %lld\n",
		static_cast<long long>(frameCount));

	afSeekFrame(file, AF_DEFAULT_TRACK, 0);
	std::vector<int32_t> samples(static_cast<size_t>(frameCount) * 2);
	afReadFrames(file, AF_DEFAULT_TRACK, samples.data(),
		static_cast<int>(frameCount));
	for (AFframecount f = 0; f < frameCount; f++)
	{
		std::printf("%lld: %d %d\n", static_cast<long long>(f),
			samples[2 * f], samples[2 * f + 1]);
	}

	afCloseFile(file);
	unlink(path.c_str());
	return EXIT_SUCCESS;
}
