/*

Copyright (c) 2023, Dominic Szablewski - https://phoboslab.org
SPDX-License-Identifier: MIT


Command line tool to convert FLAC, MP3, WAV to QOA and QOA to WAV

Define QOACONV_HAS_DRMP3 and QOACONV_HAS_DRFLAC for MP3 and FLAC support
 -"dr_mp3.h" (https://github.com/mackron/dr_libs/blob/master/dr_mp3.h)
 -"dr_flac.h" (https://github.com/mackron/dr_libs/blob/master/dr_flac.h)

Compile with: 
	gcc qoaconv.c -std=gnu99 -lm -O3 -o qoaconv

*/

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>

#ifdef QOACONV_HAS_DRMP3
	/* https://github.com/mackron/dr_libs/blob/master/dr_mp3.h */
	#define DR_MP3_IMPLEMENTATION
	#include "dr_mp3.h"
#endif

#ifdef QOACONV_HAS_DRFLAC
	/* https://github.com/mackron/dr_libs/blob/master/dr_flac.h */
	#define DR_FLAC_IMPLEMENTATION
	#include "dr_flac.h"
#endif

#define QOA_IMPLEMENTATION
#define QOA_RECORD_TOTAL_ERROR
#include "qoa.h"

#define QOACONV_STRINGIFY(x) #x
#define QOACONV_TOSTRING(x) QOACONV_STRINGIFY(x)
#define QOACONV_ABORT(...) \
	printf("Abort at line " QOACONV_TOSTRING(__LINE__) ": " __VA_ARGS__); \
	printf("\n"); \
	exit(1)
#define QOACONV_ASSERT(TEST, ...) \
	if (!(TEST)) { \
		QOACONV_ABORT(__VA_ARGS__); \
	}

#define QOACONV_STR_ENDS_WITH(S, E) (strcmp(S + strlen(S) - (sizeof(E)-1), E) == 0)



/* -----------------------------------------------------------------------------
	WAV reader / writer */

#define QOACONV_CHUNK_ID(S) \
	(((unsigned int)(S[3])) << 24 | ((unsigned int)(S[2])) << 16 | \
	 ((unsigned int)(S[1])) <<  8 | ((unsigned int)(S[0])))

void qoaconv_store_u32_le(unsigned char *buf, unsigned int v) {
	buf[0] = 0xff & (v      );
	buf[1] = 0xff & (v >>  8);
	buf[2] = 0xff & (v >> 16);
	buf[3] = 0xff & (v >> 24);
}

void qoaconv_store_u16_le(unsigned char *buf, unsigned short v) {
	buf[0] = 0xff & (v      );
	buf[1] = 0xff & (v >>  8);
}

unsigned int qoaconv_fread_u32_le(FILE *fh) {
	unsigned char buf[sizeof(unsigned int)];
	int read = fread(buf, sizeof(unsigned int), 1, fh);
	QOACONV_ASSERT(read, "Read error or unexpected end of file");
	return (buf[3] << 24) | (buf[2] << 16) | (buf[1] << 8) | buf[0];
}

unsigned short qoaconv_fread_u16_le(FILE *fh) {
	unsigned char buf[sizeof(unsigned short)];
	int read = fread(buf, sizeof(unsigned short), 1, fh);
	QOACONV_ASSERT(read, "Read error or unexpected end of file");
	return (buf[1] << 8) | buf[0];
}

/* Write the 44 byte WAV header for the given description. Returns 1 on
success, 0 on write error. Header layout lifted from
https://www.jonolick.com/code.html - public domain */
int qoaconv_wav_write_header(FILE *fh, qoa_desc *desc) {
	unsigned char header[44];
	unsigned int data_size = desc->samples * desc->channels * sizeof(short);
	unsigned int samplerate = desc->samplerate;
	unsigned short bits_per_sample = 16;
	unsigned short channels = desc->channels;

	memcpy(header +  0, "RIFF", 4);
	qoaconv_store_u32_le(header +  4, data_size + 44 - 8);
	memcpy(header +  8, "WAVEfmt ", 8);
	qoaconv_store_u32_le(header + 16, 16);
	qoaconv_store_u16_le(header + 20, 1);
	qoaconv_store_u16_le(header + 22, channels);
	qoaconv_store_u32_le(header + 24, samplerate);
	qoaconv_store_u32_le(header + 28, channels * samplerate * bits_per_sample/8);
	qoaconv_store_u16_le(header + 32, channels * bits_per_sample/8);
	qoaconv_store_u16_le(header + 34, bits_per_sample);
	memcpy(header + 36, "data", 4);
	qoaconv_store_u32_le(header + 40, data_size);

	return fwrite(header, 1, sizeof(header), fh) == sizeof(header);
}

int qoaconv_wav_write(const char *path, short *sample_data, qoa_desc *desc) {
	unsigned int data_size = desc->samples * desc->channels * sizeof(short);

	FILE *fh = fopen(path, "wb");
	QOACONV_ASSERT(fh, "Can't open %s for writing", path);
	QOACONV_ASSERT(qoaconv_wav_write_header(fh, desc), "Write error");
	fwrite((void*)sample_data, data_size, 1, fh);
	fclose(fh);
	return data_size  + 44 - 8;
}

short *qoaconv_wav_read(const char *path, qoa_desc *desc) {
	FILE *fh = fopen(path, "rb");
	QOACONV_ASSERT(fh, "Can't open %s for reading", path);

	unsigned int container_type = qoaconv_fread_u32_le(fh);
	QOACONV_ASSERT(container_type == QOACONV_CHUNK_ID("RIFF"), "Not a RIFF container");

	unsigned int wav_size = qoaconv_fread_u32_le(fh);
	unsigned int wavid = qoaconv_fread_u32_le(fh);
	QOACONV_ASSERT(wavid == QOACONV_CHUNK_ID("WAVE"), "No WAVE id found");

	unsigned int data_size = 0;
	unsigned int format_length = 0;
	unsigned int format_type = 0;
	unsigned int channels = 0;
	unsigned int samplerate = 0;
	unsigned int byte_rate = 0;
	unsigned int block_align = 0;
	unsigned int bits_per_sample = 0;

	/* Find the fmt and data chunk, skip all others */
	while (1) {
		unsigned int chunk_type = qoaconv_fread_u32_le(fh);
		unsigned int chunk_size = qoaconv_fread_u32_le(fh);

		if (chunk_type == QOACONV_CHUNK_ID("fmt ")) {
			QOACONV_ASSERT(chunk_size == 16 || chunk_size == 18, "WAV fmt chunk size missmatch");

			format_type = qoaconv_fread_u16_le(fh);
			channels = qoaconv_fread_u16_le(fh);
			samplerate = qoaconv_fread_u32_le(fh);
			byte_rate = qoaconv_fread_u32_le(fh);
			block_align = qoaconv_fread_u16_le(fh);
			bits_per_sample = qoaconv_fread_u16_le(fh);

			if (chunk_size == 18) {
				unsigned short extra_params = qoaconv_fread_u16_le(fh);
				QOACONV_ASSERT(extra_params == 0, "WAV fmt extra params not supported");
			}
		}
		else if (chunk_type == QOACONV_CHUNK_ID("data")) {
			data_size = chunk_size;
			break;
		}
		else {
			int seek_result = fseek(fh, chunk_size, SEEK_CUR);
			QOACONV_ASSERT(seek_result == 0, "Malformed RIFF header");
		}
	}

	QOACONV_ASSERT(format_type == 1, "Type in fmt chunk is not PCM");
	QOACONV_ASSERT(bits_per_sample == 16, "Bits per samples != 16");
	QOACONV_ASSERT(data_size, "No data chunk");

	unsigned char *wav_bytes = malloc(data_size);
	QOACONV_ASSERT(wav_bytes, "Malloc for %d bytes failed", data_size);
	int read = fread(wav_bytes, data_size, 1, fh);
	QOACONV_ASSERT(read, "Read error or unexpected end of file for %d bytes", data_size);
	fclose(fh);

	desc->samplerate = samplerate;
	desc->samples = data_size / (channels * (bits_per_sample/8));
	desc->channels = channels;

	return (short*)wav_bytes;
}



/* -----------------------------------------------------------------------------
	MP3 decode wrapper */

#ifdef QOACONV_HAS_DRMP3
	short *qoaconv_mp3_read(const char *path, qoa_desc *desc) {
		drmp3_uint64 samples;

		drmp3_config mp3;
		short* sample_data = drmp3_open_file_and_read_pcm_frames_s16(path, &mp3, &samples, NULL);
		QOACONV_ASSERT(sample_data, "Can't decode MP3");

		desc->samplerate = mp3.sampleRate;
		desc->channels = mp3.channels;
		desc->samples = samples;

		return sample_data;
	}
#endif



/* -----------------------------------------------------------------------------
	FLAC decode wrapper */

#ifdef QOACONV_HAS_DRFLAC
	short *qoaconv_flac_read(const char *path, qoa_desc *desc) {
		unsigned int channels;
		unsigned int samplerate;
		drflac_uint64 samples;
		short* sample_data = drflac_open_file_and_read_pcm_frames_s16(path, &channels, &samplerate, &samples, NULL);
		QOACONV_ASSERT(sample_data, "Can't decode FLAC");

		desc->samplerate = samplerate;
		desc->channels = channels;
		desc->samples = samples;

		return sample_data;
	}
#endif



/* -----------------------------------------------------------------------------
	Streaming QOA -> WAV conversion */

/* Validate the frame structure of a QOA file: all frames must have the same
number of channels and the same samplerate as the first frame, contain
1..QOA_FRAME_LEN samples (only the last frame may contain less than
QOA_FRAME_LEN), declare a frame size that exactly matches the frame's data
and the file must end exactly at the end of the last frame. The samples of
all frames must add up to the total declared in the file header.
Returns 1 if the file is valid, 0 otherwise. */
int qoaconv_qoa_validate_frames(FILE *fh, long file_size, qoa_desc *desc) {
	unsigned char header[8];
	unsigned long long total_samples = 0;
	long pos = 8; /* frames start right after the 8 byte file header */

	if (fseek(fh, pos, SEEK_SET) != 0) {
		return 0;
	}

	while (pos < file_size) {
		if (file_size - pos < 8 || fread(header, 1, 8, fh) != 8) {
			return 0;
		}

		unsigned int channels   = header[0];
		unsigned int samplerate = (header[1] << 16) | (header[2] << 8) | header[3];
		unsigned int samples    = (header[4] << 8) | header[5];
		unsigned int frame_size = (header[6] << 8) | header[7];
		unsigned int slices     = (samples + QOA_SLICE_LEN - 1) / QOA_SLICE_LEN;
		int is_last_frame = (pos + (long)frame_size == file_size);

		if (
			channels != desc->channels ||
			samplerate != desc->samplerate ||
			samples < 1 || samples > QOA_FRAME_LEN ||
			frame_size != QOA_FRAME_SIZE(channels, slices) ||
			(long)frame_size > file_size - pos ||
			(samples != QOA_FRAME_LEN && !is_last_frame)
		) {
			return 0;
		}

		total_samples += samples;
		pos += frame_size;
		if (is_last_frame) {
			break;
		}
		if (fseek(fh, (long)frame_size - 8, SEEK_CUR) != 0) {
			return 0;
		}
	}

	return pos == file_size && total_samples == desc->samples;
}

/* Convert a QOA file to WAV, decoding one frame at a time, so memory usage
stays constant regardless of the file's duration. On success returns the
number of bytes written; on failure removes any partially written output
file and returns 0. */
int qoaconv_qoa_to_wav(const char *in_path, const char *out_path, qoa_desc *desc) {
	FILE *fin = fopen(in_path, "rb");
	if (!fin) {
		return 0;
	}

	long file_size = -1;
	if (fseek(fin, 0, SEEK_END) == 0) {
		file_size = ftell(fin);
	}

	unsigned char file_header[QOA_MIN_FILESIZE];
	if (
		file_size < QOA_MIN_FILESIZE ||
		fseek(fin, 0, SEEK_SET) != 0 ||
		fread(file_header, 1, QOA_MIN_FILESIZE, fin) != QOA_MIN_FILESIZE ||
		!qoa_decode_header(file_header, QOA_MIN_FILESIZE, desc) ||
		!qoaconv_qoa_validate_frames(fin, file_size, desc)
	) {
		fclose(fin);
		return 0;
	}

	/* Refuse files that are too large to decode, same as qoa_decode() */
	unsigned long long num_frames = ((unsigned long long)desc->samples + QOA_FRAME_LEN - 1) / QOA_FRAME_LEN;
	if (num_frames * QOA_FRAME_LEN * (unsigned long long)desc->channels > 0x7fffffff) {
		fclose(fin);
		return 0;
	}

	unsigned int max_frame_size = qoa_max_frame_size(desc);
	unsigned char *frame_data = malloc(max_frame_size);
	short *sample_data = malloc(QOA_FRAME_LEN * desc->channels * sizeof(short));
	FILE *fout = fopen(out_path, "wb");

	int ok = 0;
	if (frame_data && sample_data && fout && qoaconv_wav_write_header(fout, desc)) {
		ok = (fseek(fin, 8, SEEK_SET) == 0);
		long pos = 8;
		while (ok && pos < file_size) {
			unsigned int frame_len = 0;

			/* The frame structure was validated above, so each frame fits
			into frame_data and decodes to at most QOA_FRAME_LEN samples */
			unsigned int frame_size;
			if (fread(frame_data, 1, 8, fin) != 8) { ok = 0; break; }
			frame_size = (frame_data[6] << 8) | frame_data[7];
			if (frame_size < 8 || frame_size > max_frame_size) { ok = 0; break; }
			if (fread(frame_data + 8, 1, frame_size - 8, fin) != frame_size - 8) { ok = 0; break; }
			if (!qoa_decode_frame(frame_data, frame_size, desc, sample_data, &frame_len)) { ok = 0; break; }
			if (fwrite(sample_data, sizeof(short), frame_len * desc->channels, fout) != frame_len * desc->channels) { ok = 0; break; }
			pos += frame_size;
		}
	}

	if (fout && fclose(fout) != 0) {
		ok = 0;
	}
	fclose(fin);
	free(frame_data);
	free(sample_data);

	if (!ok) {
		if (fout) {
			remove(out_path);
		}
		return 0;
	}
	return desc->samples * desc->channels * sizeof(short) + 44 - 8;
}



/* -----------------------------------------------------------------------------
	Main */

int main(int argc, char **argv) {
	QOACONV_ASSERT(argc >= 3, "\nUsage: qoaconv in.{wav,mp3,flac,qoa} out.{wav,qoa}")

	qoa_desc desc;
	short *sample_data = NULL;


	/* Convert .qoa to .wav streaming, one frame at a time, so that memory
	usage stays constant regardless of the file's duration */
	if (QOACONV_STR_ENDS_WITH(argv[1], ".qoa") && QOACONV_STR_ENDS_WITH(argv[2], ".wav")) {
		clock_t start_convert = clock();
		int bytes_written = qoaconv_qoa_to_wav(argv[1], argv[2], &desc);
		clock_t end_convert = clock();

		QOACONV_ASSERT(bytes_written, "Can't load/decode %s", argv[1]);

		printf(
			"%s: channels: %d, samplerate: %d hz, samples per channel: %d, duration: %d sec (took %.2f seconds)\n",
			argv[1], desc.channels, desc.samplerate, desc.samples, desc.samples/desc.samplerate,
			(double)(end_convert - start_convert) / CLOCKS_PER_SEC
		);
		printf(
			"%s: size: %d kb (%d bytes) = %.2f kbit/s, psnr: %.2f db (took %.2f seconds)\n",
			argv[2], bytes_written/1024, bytes_written,
			(((float)bytes_written*8)/((float)desc.samples/(float)desc.samplerate))/1024, INFINITY,
			(double)(end_convert - start_convert) / CLOCKS_PER_SEC
		);
		return 0;
	}


	/* Decode input */

	clock_t start_decode = clock();

	if (QOACONV_STR_ENDS_WITH(argv[1], ".wav")) {
		sample_data = qoaconv_wav_read(argv[1], &desc);
	}
	else if (QOACONV_STR_ENDS_WITH(argv[1], ".mp3")) {
		#ifdef QOACONV_HAS_DRMP3
			sample_data = qoaconv_mp3_read(argv[1], &desc);
		#else
			QOACONV_ABORT("qoaconv was not compiled with an MP3 decoder (QOACONV_HAS_DRMP3)");
		#endif
	}
	else if (QOACONV_STR_ENDS_WITH(argv[1], ".flac")) {
		#ifdef QOACONV_HAS_DRFLAC
			sample_data = qoaconv_flac_read(argv[1], &desc);
		#else
			QOACONV_ABORT("qoaconv was not compiled with a FLAC decoder (QOACONV_HAS_DRFLAC)");
		#endif
	}
	else if (QOACONV_STR_ENDS_WITH(argv[1], ".qoa")) {
		sample_data = qoa_read(argv[1], &desc);
	}
	else {
		QOACONV_ABORT("Unknown file type for %s", argv[1]);
	}

	clock_t end_decode = clock();

	QOACONV_ASSERT(sample_data, "Can't load/decode %s", argv[1]);

	printf(
		"%s: channels: %d, samplerate: %d hz, samples per channel: %d, duration: %d sec (took %.2f seconds)\n",
		argv[1], desc.channels, desc.samplerate, desc.samples, desc.samples/desc.samplerate,
		(double)(end_decode - start_decode) / CLOCKS_PER_SEC
	);


	/* Encode output */

	clock_t start_encode = clock();

	int bytes_written = 0;
	double psnr = INFINITY;
	if (QOACONV_STR_ENDS_WITH(argv[2], ".wav")) {
		bytes_written = qoaconv_wav_write(argv[2], sample_data, &desc);
	}
	else if (QOACONV_STR_ENDS_WITH(argv[2], ".qoa")) {
		bytes_written = qoa_write(argv[2], sample_data, &desc);
		#ifdef QOA_RECORD_TOTAL_ERROR
			if (desc.error) {
				psnr = -20.0 * log10(sqrt(desc.error/(desc.samples * desc.channels)) / 32768.0);
			}
		#endif
	}
	else {
		QOACONV_ABORT("Unknown file type for %s", argv[2]);
	}

	clock_t end_encode = clock();

	QOACONV_ASSERT(bytes_written, "Can't write/encode %s", argv[2]);
	free(sample_data);

	printf(
		"%s: size: %d kb (%d bytes) = %.2f kbit/s, psnr: %.2f db (took %.2f seconds)\n",
		argv[2], bytes_written/1024, bytes_written, 
		(((float)bytes_written*8)/((float)desc.samples/(float)desc.samplerate))/1024, psnr,
		(double)(end_encode - start_encode) / CLOCKS_PER_SEC
	);

	return 0;
}
