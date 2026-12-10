/*

Copyright (c) 2011, 2012, Simon Howard

Permission to use, copy, modify, and/or distribute this software
for any purpose with or without fee is hereby granted, provided
that the above copyright notice and this permission notice appear
in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR
CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM
LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT,
NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

 */

//
// Data structure used to read bits from an input source as a stream.
//
// This file is designed to be #included by other source files to
// make a complete decoder.
//
// The bit accumulator is 64 bits wide and kept left-aligned: the next
// bit to read is the top bit of bit_buffer.  This lets callers peek
// at a wide chunk of bits with a single shift and keeps the refill
// path cheap.
//

typedef struct {

	// Callback function to invoke to read more data from the
	// input stream.

	LHADecoderCallback callback;
	void *callback_data;

	// Bits from the input stream that are waiting to be read.
	// The valid bits are left-aligned in the 64-bit word.

	uint64_t bit_buffer;
	unsigned int bits;

} BitStreamReader;

// Initialize bit stream reader structure.

static void bit_stream_reader_init(BitStreamReader *reader,
                                   LHADecoderCallback callback,
                                   void *callback_data)
{
	reader->callback = callback;
	reader->callback_data = callback_data;

	reader->bits = 0;
	reader->bit_buffer = 0;
}

// Refill the bit accumulator until at least n bits are available.
// Returns 0 on success, or -1 if the input stream ended before enough
// bits could be read.

static int bit_stream_reader_ensure(BitStreamReader *reader,
                                    unsigned int n)
{
	uint8_t buf[8];

	if (n == 0 || reader->bits >= n) {
		return 0;
	}

	while (reader->bits < n) {
		unsigned int fill_bytes;
		size_t bytes, i;

		// Number of bytes that fit into the accumulator.

		fill_bytes = (64 - reader->bits) / 8;

		if (fill_bytes == 0) {
			return -1;
		}

		// Read from input and fill bit_buffer.

		bytes = reader->callback(buf, fill_bytes,
		                         reader->callback_data);

		// End of file?

		if (bytes == 0) {
			return -1;
		}

		for (i = 0; i < bytes; ++i) {
			reader->bit_buffer |=
			    (uint64_t) buf[i] << (64 - reader->bits - 8);
			reader->bits += 8;
		}
	}

	return 0;
}

// Return the next n bits waiting to be read from the input stream,
// without removing them.  Returns -1 for failure.

static int peek_bits(BitStreamReader *reader,
                     unsigned int n)
{
	if (n == 0) {
		return 0;
	}

	if (bit_stream_reader_ensure(reader, n) < 0) {
		return -1;
	}

	return (int) (reader->bit_buffer >> (64 - n));
}

// Read n bits from the input stream.
// Returns the result, or -1 for failure.

static int read_bits(BitStreamReader *reader,
                     unsigned int n)
{
	int result;

	result = peek_bits(reader, n);

	if (result >= 0) {
		reader->bit_buffer <<= n;
		reader->bits -= n;
	}

	return result;
}


// Read a bit from the input stream.
// Returns -1 for failure.

static int read_bit(BitStreamReader *reader)
{
	return read_bits(reader, 1);
}
