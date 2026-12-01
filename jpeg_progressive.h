// jpeg_progressive.h - Internal progressive (SOF2) JPEG output backend for jpge.
//
// This header is only used by jpge.cpp and jpeg_progressive.cpp; it is not part
// of the public jpge API. The jpeg_encoder keeps a pointer to a progressive_backend
// and feeds it the same quantized 8x8 blocks (in JPEG zigzag/spectral order) that
// the baseline path would entropy code directly. Once every source scanline has
// been submitted and the NULL terminator arrives, finish() emits the complete
// progressive bitstream: SOI/APP0/DQT/SOF2/DHT, the fixed four-group scan
// order (interleaved DC first Al=1, per-component AC first Al=1, interleaved DC
// refinement Ah=1/Al=0, per-component AC refinement Ah=1/Al=0), and a single EOI.
#ifndef JPGE_PROGRESSIVE_H
#define JPGE_PROGRESSIVE_H

#include "jpge.h"

namespace jpge
{
	class progressive_backend
	{
	public:
		progressive_backend();
		~progressive_backend();

		// Allocates the whole-image quantized coefficient cache.
		//   stream  : output stream the finished JPEG is written to
		//   nc      : number of frame components (1 or 3)
		//   hs, vs  : horizontal/vertical sampling factors per component (1..2)
		//   img_w/h : real source image dimensions in pixels
		//   cbw/cbh : padded block-grid dimensions per component, in 8x8 blocks
		//             (the grid covered by interleaved MCUs, including edge padding)
		//   qt      : quantization tables in zigzag order, qt[0] = luma, qt[1] = chroma
		// Returns false on overflow/out-of-memory.
		bool init(output_stream* stream, int nc, const uint8 hs[3], const uint8 vs[3],
		          int img_w, int img_h, const int cbw[3], const int cbh[3],
		          const int32 qt[2][64]);

		// Stores one fully DCT/quantized block. coeff[0] is DC, coeff[1..63] are AC
		// coefficients in JPEG zigzag (spectral) order. (bx,by) index the padded
		// component block grid passed to init().
		bool store_block(int component, int bx, int by, const int16 coeff[64]);

		// Counts scan symbols, builds legal Huffman tables, then writes all markers
		// and scans plus the final EOI. Returns false if allocation or a stream write
		// failed.
		bool finish();

		void deinit();

	private:
		progressive_backend(const progressive_backend&);
		progressive_backend& operator=(const progressive_backend&);

		struct impl;
		impl* m_p;
	};

} // namespace jpge

#endif // JPGE_PROGRESSIVE_H
