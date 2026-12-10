// Copyright (C) 2016  Lukas Lalinsky
// Distributed under the MIT license, see the LICENSE file for details.

#include "fingerprint_decompressor.h"
#include "debug.h"
#include "utils/pack_int3_array.h"
#include "utils/pack_int5_array.h"
#include "utils/unpack_int3_array.h"
#include "utils/unpack_int5_array.h"
#include "utils.h"

namespace chromaprint {

static const int kMaxNormalValue = 7;
static const int kNormalBits = 3;
static const int kExceptionBits = 5;

FingerprintDecompressor::FingerprintDecompressor()
{
}

bool FingerprintDecompressor::UnpackBits()
{
	int last_bit = 0;
	uint32_t value = 0;
	size_t exceptional_index = 0;
	m_output.clear();
	m_output.reserve(m_size);
	for (size_t j = 0; j < m_bits.size(); j++) {
		int bit = m_bits[j];
		// A normal value of kMaxNormalValue marks an exceptional distance
		// whose extra bits follow in m_exceptional_bits; fold it in here
		// instead of running a separate pass over m_bits.
		if (bit == kMaxNormalValue) {
			bit += m_exceptional_bits[exceptional_index++];
		}
		if (bit == 0) {
			m_output.push_back(value);
			last_bit = 0;
		} else {
			last_bit += bit;
			if (last_bit > 32) {
				DEBUG("FingerprintDecompressor::Decompress() -- Invalid fingerprint (bit position past 32)");
				return false;
			}
			value ^= uint32_t(1) << (last_bit - 1);
		}
	}
	return true;
}

bool FingerprintDecompressor::DecompressHeader(const std::string &input)
{
	if (input.size() < 4) {
		DEBUG("FingerprintDecompressor::Decompress() -- Invalid fingerprint (shorter than 4 bytes)");
		return false;
	}

	m_algorithm = input[0];

	m_size =
		((size_t)((unsigned char)(input[1])) << 16) |
		((size_t)((unsigned char)(input[2])) <<  8) |
		((size_t)((unsigned char)(input[3]))      );

	return true;
}


bool FingerprintDecompressor::Decompress(const std::string &input)
{
	if (!DecompressHeader(input)) {
		return false;
	}

	if (m_size == 0) {
		// An empty fingerprint has no body, so anything after the header is
		// trailing data, ignored like trailing data after any fingerprint.
		m_output.clear();
		return true;
	}

	size_t offset = 4;
	m_bits.resize(GetUnpackedInt3ArraySize(input.size() - offset));
	UnpackInt3Array(input.begin() + offset, input.end(), m_bits.begin());

	size_t found_values = 0, num_exceptional_bits = 0;
	for (size_t i = 0; i < m_bits.size(); i++) {
		if (m_bits[i] == 0) {
			found_values += 1;
			if (found_values == m_size) {
				m_bits.resize(i + 1);
				break;
			}
		} else if (m_bits[i] == kMaxNormalValue) {
			num_exceptional_bits += 1;
		}
	}

	if (found_values != m_size) {
		DEBUG("FingerprintDecompressor::Decompress() -- Invalid fingerprint (too short, not enough input for normal bits)");
		return false;
	}

	offset += GetPackedInt3ArraySize(m_bits.size());
	if (input.size() < offset + GetPackedInt5ArraySize(num_exceptional_bits)) {
		DEBUG("FingerprintDecompressor::Decompress() -- Invalid fingerprint (too short, not enough input for exceptional bits)");
		return false;
	}

	if (num_exceptional_bits) {
		m_exceptional_bits.resize(GetUnpackedInt5ArraySize(GetPackedInt5ArraySize(num_exceptional_bits)));
		UnpackInt5Array(input.begin() + offset,
						input.begin() + offset + GetPackedInt5ArraySize(num_exceptional_bits),
						m_exceptional_bits.begin());
	}

	return UnpackBits();
}

}; // namespace chromaprint
