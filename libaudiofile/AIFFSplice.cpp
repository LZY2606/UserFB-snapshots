/*
	Audio File Library
	Copyright (C) 2024, Audio File Library contributors

	This library is free software; you can redistribute it and/or
	modify it under the terms of the GNU Lesser General Public
	License as published by the Free Software Foundation; either
	version 2.1 of the License, or (at your option) any later version.

	This library is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
	Lesser General Public License for more details.

	You should have received a copy of the GNU Lesser General Public
	License along with this library; if not, write to the
	Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
	Boston, MA  02110-1301  USA
*/

/*
	AIFFSplice.cpp

	In-place frame-level editing (insertion and deletion of native
	big-endian interleaved PCM) for plain, uncompressed AIFF files.
	The audio is moved through a fixed-size buffer so the amount of
	scratch memory does not grow with the duration of the recording.
*/

#include "config.h"
#include "AIFF.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "File.h"
#include "Instrument.h"
#include "Marker.h"
#include "Track.h"
#include "afinternal.h"
#include "audiofile.h"
#include "error.h"
#include "modules/ModuleState.h"
#include "util.h"

namespace
{

/* Fixed scratch buffer size; independent of the file's duration. */
const size_t kSpliceBufferSize = 64 * 1024;

struct ChunkRecord
{
	uint8_t id[4];
	uint32_t size;		/* chunk size field (excludes pad byte) */
	off_t headerPos;	/* file offset of the chunk id */
	off_t dataPos;		/* file offset of the chunk data */
	bool padded;		/* an odd-sized chunk carries one pad byte */
};

struct MarkerInfo
{
	uint16_t id;
	uint32_t position;
	off_t positionOffset;	/* file offset of the position field */
};

struct LoopInfo
{
	uint16_t mode;
	uint16_t beginMarker;
	uint16_t endMarker;
	off_t modeOffset;
	off_t beginOffset;
	off_t endOffset;
};

struct EditState
{
	off_t fileLength;
	uint32_t formSize;

	ChunkRecord *chunks;
	size_t chunkCount;
	size_t chunkCapacity;
	ssize_t ssndIndex;

	/* COMM chunk. */
	off_t commHeader;
	off_t commFrameOffset;
	uint32_t commFrames;
	bool commAfterSsnd;
	uint16_t channels;
	uint16_t sampleWidth;
	uint32_t frameBytes;

	/* SSND chunk. */
	off_t ssndHeader;
	uint32_t ssndSize;
	bool ssndPadded;
	uint32_t ssndOffset;
	uint32_t ssndBlockSize;
	off_t pcmStart;
	uint64_t pcmBytes;

	/* MARK chunk (optional). */
	MarkerInfo *markers;
	size_t markerCount;
	off_t markHeader;
	bool markAfterSsnd;

	/* INST chunk (optional). */
	bool hasInst;
	off_t instHeader;
	bool instAfterSsnd;
	LoopInfo loops[2];
};

bool readAt(File *f, off_t pos, void *buffer, size_t nbytes)
{
	if (f->seek(pos, File::SeekFromBeginning) != pos)
		return false;
	return f->read(buffer, nbytes) == static_cast<ssize_t>(nbytes);
}

bool writeAt(File *f, off_t pos, const void *buffer, size_t nbytes)
{
	if (f->seek(pos, File::SeekFromBeginning) != pos)
		return false;
	return f->write(buffer, nbytes) == static_cast<ssize_t>(nbytes);
}

bool readBE16(File *f, off_t pos, uint16_t *value)
{
	uint8_t b[2];
	if (!readAt(f, pos, b, 2))
		return false;
	*value = static_cast<uint16_t>((b[0] << 8) | b[1]);
	return true;
}

bool readBE32(File *f, off_t pos, uint32_t *value)
{
	uint8_t b[4];
	if (!readAt(f, pos, b, 4))
		return false;
	*value = (static_cast<uint32_t>(b[0]) << 24) |
		(static_cast<uint32_t>(b[1]) << 16) |
		(static_cast<uint32_t>(b[2]) << 8) |
		static_cast<uint32_t>(b[3]);
	return true;
}

bool writeBE16(File *f, off_t pos, uint16_t value)
{
	uint8_t b[2] = { static_cast<uint8_t>(value >> 8),
		static_cast<uint8_t>(value) };
	return writeAt(f, pos, b, 2);
}

bool writeBE32(File *f, off_t pos, uint32_t value)
{
	uint8_t b[4] = {
		static_cast<uint8_t>(value >> 24),
		static_cast<uint8_t>(value >> 16),
		static_cast<uint8_t>(value >> 8),
		static_cast<uint8_t>(value)
	};
	return writeAt(f, pos, b, 4);
}

bool idIs(const uint8_t id[4], const char *tag)
{
	return memcmp(id, tag, 4) == 0;
}

bool addChunk(EditState *state, const ChunkRecord &record)
{
	if (state->chunkCount == state->chunkCapacity)
	{
		size_t newCapacity = state->chunkCapacity ?
			state->chunkCapacity * 2 : 8;
		ChunkRecord *grown = static_cast<ChunkRecord *>(
			realloc(state->chunks, newCapacity * sizeof (ChunkRecord)));
		if (!grown)
			return false;
		state->chunks = grown;
		state->chunkCapacity = newCapacity;
	}
	state->chunks[state->chunkCount++] = record;
	return true;
}

void freeEditState(EditState *state)
{
	if (!state)
		return;
	free(state->chunks);
	free(state->markers);
	free(state);
}

/*
	Move a byte range within the file by a signed delta.  Overlapping
	moves are handled by copying back-to-front when growing and
	front-to-back when shrinking.
*/
bool shiftRange(File *f, off_t from, uint64_t length, int64_t delta,
	uint8_t *buffer, size_t bufferSize)
{
	if (delta == 0 || length == 0)
		return true;

	uint64_t done = 0;
	while (done < length)
	{
		size_t n = bufferSize;
		if (length - done < n)
			n = static_cast<size_t>(length - done);

		off_t source;
		if (delta > 0)
			source = from + static_cast<off_t>(length - done - n);
		else
			source = from + static_cast<off_t>(done);

		if (!readAt(f, source, buffer, n))
			return false;
		if (!writeAt(f, source + delta, buffer, n))
			return false;

		done += n;
	}
	return true;
}

/*
	Parse the MARK chunk independently of the generic readInit() path
	and validate marker ids and positions.
*/
status parseMarkers(File *f, EditState *state, const ChunkRecord &chunk,
	uint32_t frameCount)
{
	off_t pos = chunk.dataPos;
	off_t end = chunk.dataPos + chunk.size;

	uint16_t numMarkers;
	if (!readBE16(f, pos, &numMarkers))
		return AF_FAIL;
	pos += 2;

	state->markers = static_cast<MarkerInfo *>(
		numMarkers ? _af_malloc(numMarkers * sizeof (MarkerInfo)) : NULL);
	if (numMarkers && !state->markers)
		return AF_FAIL;
	state->markerCount = numMarkers;
	state->markHeader = chunk.headerPos;
	state->markAfterSsnd = chunk.headerPos >
		state->chunks[state->ssndIndex].headerPos;

	for (uint16_t i = 0; i < numMarkers; i++)
	{
		if (pos + 7 > end)
			return AF_FAIL;

		uint16_t id;
		uint32_t position;
		if (!readBE16(f, pos, &id))
			return AF_FAIL;
		if (!readBE32(f, pos + 2, &position))
			return AF_FAIL;

		uint8_t nameLength;
		if (!readAt(f, pos + 6, &nameLength, 1))
			return AF_FAIL;

		for (size_t j = 0; j < i; j++)
		{
			if (state->markers[j].id == id)
			{
				_af_error(AF_BAD_AIFF_MARK,
					"duplicate marker id %d", id);
				return AF_FAIL;
			}
		}

		if (position > frameCount)
		{
			_af_error(AF_BAD_MARKPOS,
				"marker id %d position %u is beyond the last frame",
				id, position);
			return AF_FAIL;
		}

		state->markers[i].id = id;
		state->markers[i].position = position;
		state->markers[i].positionOffset = pos + 2;

		/* id (2) + position (4) + length byte (1) + name + pad. */
		off_t entryBytes = 7 + nameLength + (nameLength % 2 == 0 ? 1 : 0);
		pos += entryBytes;
		if (pos > end)
			return AF_FAIL;
	}

	return AF_SUCCEED;
}

const MarkerInfo *findMarker(const EditState *state, uint16_t id)
{
	for (size_t i = 0; i < state->markerCount; i++)
		if (state->markers[i].id == id)
			return &state->markers[i];
	return NULL;
}

status parseInstrument(File *f, EditState *state, const ChunkRecord &chunk)
{
	if (chunk.size < 20)
		return AF_FAIL;

	state->hasInst = true;
	state->instHeader = chunk.headerPos;
	state->instAfterSsnd = chunk.headerPos >
		state->chunks[state->ssndIndex].headerPos;

	static const off_t kFieldOffset[2][3] =
	{
		{ 8, 10, 12 },	/* sustain loop: mode, begin, end */
		{ 14, 16, 18 }	/* release loop: mode, begin, end */
	};

	for (int loop = 0; loop < 2; loop++)
	{
		LoopInfo *info = &state->loops[loop];
		if (!readBE16(f, chunk.dataPos + kFieldOffset[loop][0], &info->mode) ||
			!readBE16(f, chunk.dataPos + kFieldOffset[loop][1],
				&info->beginMarker) ||
			!readBE16(f, chunk.dataPos + kFieldOffset[loop][2],
				&info->endMarker))
			return AF_FAIL;

		info->modeOffset = chunk.dataPos + kFieldOffset[loop][0];
		info->beginOffset = chunk.dataPos + kFieldOffset[loop][1];
		info->endOffset = chunk.dataPos + kFieldOffset[loop][2];

		if (info->mode != AF_LOOP_MODE_NOLOOP)
		{
			const MarkerInfo *begin = findMarker(state, info->beginMarker);
			const MarkerInfo *end = findMarker(state, info->endMarker);
			if (!begin || !end)
			{
				_af_error(AF_BAD_AIFF_INST,
					"active loop %d references a missing marker",
					loop + 1);
				return AF_FAIL;
			}
			if (begin->position > end->position)
			{
				_af_error(AF_BAD_AIFF_INST,
					"active loop %d has an inverted endpoint", loop + 1);
				return AF_FAIL;
			}
		}
	}

	return AF_SUCCEED;
}

uint32_t mapPosition(uint32_t x, AFframecount start,
	AFframecount eraseFrames, AFframecount insertFrames)
{
	AFframecount eraseEnd = start + eraseFrames;
	if (x < static_cast<uint32_t>(start))
		return x;
	if (x < static_cast<uint32_t>(eraseEnd))
		return static_cast<uint32_t>(start + insertFrames);
	return static_cast<uint32_t>(
		static_cast<AFframecount>(x) + insertFrames - eraseFrames);
}

} // namespace

AIFFFile::~AIFFFile()
{
	freeEditState(static_cast<EditState *>(m_editState));
}

/*
	Verify that the opened file is a plain, editable AIFF file and
	record the chunk layout needed for later splices.  The file is
	not modified here, so an unsupported file is rejected before the
	handle is returned.
*/
status AIFFFile::prepareForEditing()
{
	if (m_fileFormat != AF_FILE_AIFF)
	{
		_af_error(AF_BAD_FILEFMT,
			"in-place editing is supported only for AIFF files");
		return AF_FAIL;
	}

	if (!m_seekok || !m_fh)
	{
		_af_error(AF_BAD_LSEEK, "editing requires a seekable file");
		return AF_FAIL;
	}

	File *f = m_fh;
	off_t fileLength = f->length();
	if (fileLength < 12)
		return AF_FAIL;

	uint8_t header[12];
	if (!readAt(f, 0, header, 12))
		return AF_FAIL;
	if (memcmp(header, "FORM", 4) != 0 ||
		memcmp(header + 8, "AIFF", 4) != 0)
		return AF_FAIL;

	uint32_t formSize = (static_cast<uint32_t>(header[4]) << 24) |
		(static_cast<uint32_t>(header[5]) << 16) |
		(static_cast<uint32_t>(header[6]) << 8) |
		static_cast<uint32_t>(header[7]);
	if (static_cast<off_t>(8) + formSize != fileLength)
	{
		_af_error(AF_BAD_AIFF_FORM, "FORM size does not match file length");
		return AF_FAIL;
	}

	EditState *state = static_cast<EditState *>(_af_calloc(1,
		sizeof (EditState)));
	if (!state)
		return AF_FAIL;
	state->ssndIndex = -1;
	state->fileLength = fileLength;
	state->formSize = formSize;

	Track *track = getTrack();
	if (!track)
	{
		freeEditState(state);
		return AF_FAIL;
	}

	off_t pos = 12;
	off_t end = 8 + static_cast<off_t>(formSize);
	int commCount = 0, ssndCount = 0, markCount = 0, instCount = 0;

	while (pos + 8 <= end)
	{
		ChunkRecord record;
		if (!readAt(f, pos, record.id, 4))
			goto fail;
		uint32_t chunkSize;
		if (!readBE32(f, pos + 4, &chunkSize))
			goto fail;

		record.size = chunkSize;
		record.headerPos = pos;
		record.dataPos = pos + 8;
		record.padded = (chunkSize & 1) != 0;

		off_t next = pos + 8 + chunkSize + (record.padded ? 1 : 0);
		if (next > end)
			goto fail;

		if (idIs(record.id, "COMM"))
		{
			commCount++;
			state->commHeader = record.headerPos;
		}
		else if (idIs(record.id, "SSND"))
		{
			ssndCount++;
			state->ssndHeader = record.headerPos;
		}
		else if (idIs(record.id, "MARK"))
		{
			markCount++;
			state->markHeader = record.headerPos;
		}
		else if (idIs(record.id, "INST"))
		{
			instCount++;
			state->instHeader = record.headerPos;
		}

		if (!addChunk(state, record))
			goto fail;
		pos = next;
	}

	if (pos != end)
		goto fail;

	if (commCount != 1 || ssndCount != 1 || markCount > 1 || instCount > 1)
	{
		_af_error(AF_BAD_AIFF_HEADER,
			"editing requires exactly one COMM and SSND chunk and at "
			"most one MARK and INST chunk");
		goto fail;
	}

	for (size_t i = 0; i < state->chunkCount; i++)
	{
		if (idIs(state->chunks[i].id, "SSND"))
		{
			state->ssndIndex = static_cast<ssize_t>(i);
			break;
		}
	}
	assert(state->ssndIndex >= 0);

	{
		bool foundComm = false;
		for (size_t i = 0; i < state->chunkCount; i++)
		{
			if (idIs(state->chunks[i].id, "COMM"))
			{
				const ChunkRecord &c = state->chunks[i];
				if (c.size < 18)
					goto fail;

				uint16_t channels, sampleWidth;
				uint32_t frameCount;
				if (!readBE16(f, c.dataPos, &channels) ||
					!readBE32(f, c.dataPos + 2, &frameCount) ||
					!readBE16(f, c.dataPos + 6, &sampleWidth))
					goto fail;

				if (channels == 0 ||
					(sampleWidth != 8 && sampleWidth != 16 &&
					sampleWidth != 24 && sampleWidth != 32))
				{
					_af_error(AF_BAD_WIDTH,
						"editing supports 8, 16, 24 and 32-bit PCM");
					goto fail;
				}

				state->commHeader = c.headerPos;
				state->commFrameOffset = c.dataPos + 2;
				state->commFrames = frameCount;
				state->commAfterSsnd =
					c.headerPos > state->ssndHeader;
				state->channels = channels;
				state->sampleWidth = sampleWidth;
				state->frameBytes =
					static_cast<uint32_t>(sampleWidth / 8) * channels;
				foundComm = true;
				break;
			}
		}
		if (!foundComm)
			goto fail;
	}

	if (track->f.sampleFormat != AF_SAMPFMT_TWOSCOMP ||
		track->f.compressionType != AF_COMPRESSION_NONE ||
		track->f.byteOrder != AF_BYTEORDER_BIGENDIAN)
	{
		_af_error(AF_BAD_COMPRESSION,
			"editing supports only uncompressed big-endian integer PCM");
		goto fail;
	}

	{
		const ChunkRecord &ssnd = state->chunks[state->ssndIndex];
		uint32_t offset, blockSize;
		if (!readBE32(f, ssnd.dataPos, &offset) ||
			!readBE32(f, ssnd.dataPos + 4, &blockSize))
			goto fail;
		if (static_cast<uint64_t>(offset) + 8 > ssnd.size)
		{
			_af_error(AF_BAD_AIFF_SSND, "SSND offset exceeds chunk size");
			goto fail;
		}

		state->ssndHeader = ssnd.headerPos;
		state->ssndSize = ssnd.size;
		state->ssndPadded = ssnd.padded;
		state->ssndOffset = offset;
		state->ssndBlockSize = blockSize;
		state->pcmStart = ssnd.dataPos + 8 + offset;
		state->pcmBytes = static_cast<uint64_t>(ssnd.size) - 8 - offset;

		if (state->pcmBytes % state->frameBytes != 0)
		{
			_af_error(AF_BAD_AIFF_SSND,
				"SSND data do not contain whole frames");
			goto fail;
		}

		uint64_t framesInPcm = state->pcmBytes / state->frameBytes;
		if (framesInPcm != state->commFrames)
		{
			_af_error(AF_BAD_SAMPCNT,
				"COMM frame count does not match the PCM data");
			goto fail;
		}
		if (static_cast<AFframecount>(framesInPcm) !=
			track->totalfframes)
			goto fail;
	}

	for (size_t i = 0; i < state->chunkCount; i++)
	{
		const ChunkRecord &chunk = state->chunks[i];
		if (idIs(chunk.id, "MARK"))
		{
			if (parseMarkers(f, state, chunk, state->commFrames) !=
				AF_SUCCEED)
				goto fail;
		}
		else if (idIs(chunk.id, "INST"))
		{
			if (parseInstrument(f, state, chunk) != AF_SUCCEED)
				goto fail;
		}
	}

	m_editState = state;
	return AF_SUCCEED;

fail:
	freeEditState(state);
	return AF_FAIL;
}

status AIFFFile::spliceFrames(int trackID, AFframecount start,
	AFframecount eraseFrames, const void *insertPCM,
	AFframecount insertFrames)
{
	EditState *state = static_cast<EditState *>(m_editState);
	if (!state || !m_editCapable)
	{
		_af_error(AF_BAD_ACCMODE, "file is not open for editing");
		return AF_FAIL;
	}

	Track *track = getTrack(trackID);
	if (!track)
		return AF_FAIL;

	if (start < 0 || eraseFrames < 0 || insertFrames < 0)
	{
		_af_error(AF_BAD_FRAME, "negative splice parameter");
		return AF_FAIL;
	}

	AFframecount oldFrames = track->totalfframes;
	if (start > oldFrames || eraseFrames > oldFrames - start)
	{
		_af_error(AF_BAD_FRAME, "splice range is beyond the end of the file");
		return AF_FAIL;
	}

	uint32_t frameBytes = state->frameBytes;

	/* Overflow-checked byte arithmetic. */
	if (insertFrames > static_cast<AFframecount>(UINT32_MAX) ||
		insertFrames > static_cast<AFframecount>(UINT32_MAX / frameBytes))
	{
		_af_error(AF_BAD_FRAMECNT, "splice length overflow");
		return AF_FAIL;
	}
	uint64_t insertBytes = static_cast<uint64_t>(insertFrames) * frameBytes;
	if (insertFrames > 0 && !insertPCM)
	{
		_af_error(AF_BAD_FRAME,
			"insert PCM data must be provided for a non-empty insertion");
		return AF_FAIL;
	}

	AFframecount newFrames = oldFrames - eraseFrames + insertFrames;
	if (newFrames < 0 || newFrames > static_cast<AFframecount>(UINT32_MAX))
	{
		_af_error(AF_BAD_FRAMECNT, "resulting frame count overflows");
		return AF_FAIL;
	}

	int64_t frameDelta = static_cast<int64_t>(insertFrames) -
		static_cast<int64_t>(eraseFrames);
	int64_t byteDelta = frameDelta * static_cast<int64_t>(frameBytes);

	uint64_t newPcmBytes =
		static_cast<uint64_t>(newFrames) * frameBytes;
	if (newPcmBytes > UINT32_MAX)
	{
		_af_error(AF_BAD_FRAMECNT, "resulting PCM size overflows");
		return AF_FAIL;
	}

	uint64_t newSsndSize64 =
		static_cast<uint64_t>(state->ssndSize) + byteDelta;
	if (newSsndSize64 > UINT32_MAX)
	{
		_af_error(AF_BAD_FRAMECNT, "resulting SSND chunk overflows");
		return AF_FAIL;
	}
	uint32_t newSsndSize = static_cast<uint32_t>(newSsndSize64);
	bool newSsndPadded = (newSsndSize & 1) != 0;
	int padChange = static_cast<int>(newSsndPadded) -
		static_cast<int>(state->ssndPadded);
	int64_t ssndShift = byteDelta + padChange;

	int64_t newFormSize = static_cast<int64_t>(state->formSize) +
		ssndShift;
	if (newFormSize < 0 || newFormSize > UINT32_MAX ||
		(newFormSize & 1) != 0)
	{
		_af_error(AF_BAD_FRAMECNT, "resulting FORM size overflows");
		return AF_FAIL;
	}
	off_t newFileLength = state->fileLength +
		static_cast<off_t>(ssndShift);
	if (newFileLength < 12)
	{
		_af_error(AF_BAD_FRAMECNT, "resulting file is too small");
		return AF_FAIL;
	}

	/* A splice which changes nothing still counts as success. */
	if (eraseFrames == 0 && insertFrames == 0)
		return AF_SUCCEED;

	/*
		Map the read cursor using the same anchor rule as markers
		before any file state changes.
	*/
	AFframecount savedCursor = track->nextvframe;
	if (savedCursor < 0)
		savedCursor = 0;
	else if (savedCursor > oldFrames)
		savedCursor = oldFrames;
	AFframecount newCursor = mapPosition(
		static_cast<uint32_t>(savedCursor),
		start, eraseFrames, insertFrames);

	File *f = m_fh;
	uint8_t *buffer = static_cast<uint8_t *>(
		malloc(kSpliceBufferSize));
	if (!buffer)
	{
		_af_error(AF_BAD_MALLOC, "could not allocate splice buffer");
		return AF_FAIL;
	}

	bool ok = true;

	AFframecount suffixStart = start + eraseFrames;
	off_t commFrameOffset = state->commFrameOffset;

	/*
		Relocate the retained suffix frames:
		[suffixStart, oldFrames) moves to start + insertFrames.
		The SSND offset area and chunk headers are never touched.
	*/
	struct Mover
	{
		static bool moveAudioSuffix(File *f, EditState *state,
			AFframecount oldFrames, AFframecount suffixStart,
			int64_t byteDelta, uint32_t frameBytes, uint8_t *buffer)
		{
			if (byteDelta == 0 || suffixStart >= oldFrames)
				return true;
			AFframecount suffixFrames = oldFrames - suffixStart;
			uint64_t suffixBytes =
				static_cast<uint64_t>(suffixFrames) * frameBytes;
			off_t suffixPos = state->pcmStart +
				static_cast<off_t>(suffixStart) * frameBytes;
			return shiftRange(f, suffixPos, suffixBytes, byteDelta,
				buffer, kSpliceBufferSize);
		}

		static bool moveTrailingChunks(File *f, EditState *state,
			int64_t shift, uint8_t *buffer)
		{
			if (shift == 0)
				return true;
			if (shift > 0)
			{
				/* Back-to-front so a growing move never clobbers data. */
				for (ssize_t i = static_cast<ssize_t>(
						state->chunkCount) - 1;
					i > state->ssndIndex; i--)
				{
					ChunkRecord &c = state->chunks[i];
					uint64_t len = 8 + c.size + (c.padded ? 1 : 0);
					if (!shiftRange(f, c.headerPos, len, shift,
						buffer, kSpliceBufferSize))
						return false;
				}
			}
			else
			{
				/* Front-to-back so a shrinking move never clobbers. */
				for (size_t i = static_cast<size_t>(
						state->ssndIndex + 1);
					i < state->chunkCount; i++)
				{
					ChunkRecord &c = state->chunks[i];
					uint64_t len = 8 + c.size + (c.padded ? 1 : 0);
					if (!shiftRange(f, c.headerPos, len, shift,
						buffer, kSpliceBufferSize))
						return false;
				}
			}

			for (size_t i = static_cast<size_t>(state->ssndIndex + 1);
				i < state->chunkCount; i++)
			{
				state->chunks[i].headerPos +=
					static_cast<off_t>(shift);
				state->chunks[i].dataPos +=
					static_cast<off_t>(shift);
			}
			return true;
		}
	};

	/*
		Move order matters.  When growing, the data nearest the end
		(trailing chunks) must be displaced before the audio gap is
		opened; when shrinking, the audio suffix closes the gap
		before the trailing chunks follow.
	*/
	if (byteDelta >= 0)
	{
		if (!Mover::moveTrailingChunks(f, state, ssndShift, buffer) ||
			!Mover::moveAudioSuffix(f, state, oldFrames, suffixStart,
				byteDelta, frameBytes, buffer))
		{
			ok = false;
			goto done;
		}
	}
	else
	{
		if (!Mover::moveAudioSuffix(f, state, oldFrames, suffixStart,
				byteDelta, frameBytes, buffer) ||
			!Mover::moveTrailingChunks(f, state, ssndShift, buffer))
		{
			ok = false;
			goto done;
		}
	}

	/*
		Now that the gap is opened (or the hole closed), overwrite the
		splice region with the native big-endian insertion bytes.
	*/
	if (insertBytes > 0)
	{
		off_t dst = state->pcmStart +
			static_cast<off_t>(start) * frameBytes;
		const uint8_t *src = static_cast<const uint8_t *>(insertPCM);
		uint64_t left = insertBytes;
		while (left > 0)
		{
			size_t n = kSpliceBufferSize;
			if (left < n)
				n = static_cast<size_t>(left);
			if (!writeAt(f, dst, src, n))
			{
				ok = false;
				goto done;
			}
			dst += n;
			src += n;
			left -= n;
		}
	}

	/* 4. Update FORM, COMM and SSND size fields. */
	if (state->commAfterSsnd)
	{
		commFrameOffset += static_cast<off_t>(ssndShift);
		state->commFrameOffset = commFrameOffset;
		state->commHeader += static_cast<off_t>(ssndShift);
	}
	if (!writeBE32(f, 4, static_cast<uint32_t>(newFormSize)) ||
		!writeBE32(f, commFrameOffset,
			static_cast<uint32_t>(newFrames)) ||
		!writeBE32(f, state->ssndHeader + 4, newSsndSize))
	{
		ok = false;
		goto done;
	}

	/* Keep the parity pad byte defined as zero. */
	if (newSsndPadded)
	{
		uint8_t zero = 0;
		off_t padPosition = state->ssndHeader + 8 + newSsndSize;
		if (!writeAt(f, padPosition, &zero, 1))
		{
			ok = false;
			goto done;
		}
	}

	/* 5. Remap marker positions in the file and in the handle. */
	for (size_t i = 0; i < state->markerCount; i++)
	{
		MarkerInfo *info = &state->markers[i];
		off_t positionOffset = info->positionOffset;
		if (state->markAfterSsnd)
			positionOffset += static_cast<off_t>(ssndShift);
		info->positionOffset = positionOffset;

		uint32_t newPosition = mapPosition(info->position, start,
			eraseFrames, insertFrames);
		info->position = newPosition;
		if (!writeBE32(f, positionOffset, newPosition))
		{
			ok = false;
			goto done;
		}
	}

	if (track->markers)
	{
		for (int i = 0; i < track->markerCount; i++)
		{
			uint32_t oldPosition =
				static_cast<uint32_t>(track->markers[i].position);
			track->markers[i].position = mapPosition(oldPosition,
				start, eraseFrames, insertFrames);
		}
	}

	/*
		6. Disable loops whose endpoints now meet or cross.  Marker
		ids and every other INST parameter are preserved.
	*/
	if (state->hasInst)
	{
		if (state->instAfterSsnd)
		{
			state->instHeader += static_cast<off_t>(ssndShift);
			for (int loop = 0; loop < 2; loop++)
			{
				state->loops[loop].modeOffset +=
					static_cast<off_t>(ssndShift);
				state->loops[loop].beginOffset +=
					static_cast<off_t>(ssndShift);
				state->loops[loop].endOffset +=
					static_cast<off_t>(ssndShift);
			}
		}

		if (m_instrumentCount > 0)
		{
			Instrument *instrument = &m_instruments[0];
			for (int loop = 0; loop < instrument->loopCount &&
				loop < 2; loop++)
			{
				Loop *live = &instrument->loops[loop];
				LoopInfo *info = &state->loops[loop];
				if (live->mode != AF_LOOP_MODE_NOLOOP)
				{
					const MarkerInfo *begin =
						findMarker(state, info->beginMarker);
					const MarkerInfo *end =
						findMarker(state, info->endMarker);
					if (begin && end &&
						begin->position >= end->position)
					{
						live->mode = AF_LOOP_MODE_NOLOOP;
						info->mode = AF_LOOP_MODE_NOLOOP;
						if (!writeBE16(f, info->modeOffset,
							AF_LOOP_MODE_NOLOOP))
						{
							ok = false;
							goto done;
						}
					}
				}
			}
		}
	}

	/* 7. Release any trailing bytes freed by a deletion. */
	if (newFileLength < state->fileLength)
	{
		if (f->truncate(newFileLength) != 0)
		{
			ok = false;
			goto done;
		}
	}

	/*
		8. Refresh the cached layout so repeated splices operate on
		   the result just written.
	*/
	state->fileLength = newFileLength;
	state->formSize = static_cast<uint32_t>(newFormSize);
	state->ssndSize = newSsndSize;
	state->ssndPadded = newSsndPadded;
	state->pcmBytes = newPcmBytes;
	state->commFrames = static_cast<uint32_t>(newFrames);
	if (state->markAfterSsnd)
		state->markHeader += static_cast<off_t>(ssndShift);

	/* 9. Update the live handle and discard buffered module state. */
	track->totalfframes = newFrames;
	track->totalvframes = newFrames;
	track->data_size = static_cast<AFfileoffset>(newPcmBytes);
	track->fpos_after_data =
		state->pcmStart + static_cast<off_t>(newPcmBytes);
	track->nextfframe = newCursor;
	track->nextvframe = newCursor;
	track->fpos_next_frame = state->pcmStart +
		static_cast<off_t>(newCursor) * frameBytes;
	track->frames2ignore = 0;
	track->ms->setDirty();

done:
	free(buffer);
	if (!ok)
	{
		_af_error(AF_BAD_WRITE, "AIFF splice failed");
		return AF_FAIL;
	}
	return AF_SUCCEED;
}
