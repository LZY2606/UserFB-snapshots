# jpeg-compressor

A small (~1000 lines), easy to use public domain (or Apache 2.0) C++ class in a single source file [jpge.cpp](https://github.com/orian/jpeg-compressor/blob/master/jpge.cpp) that writes baseline [JPEG](http://en.wikipedia.org/wiki/JPEG) compressed images, and (via the added `jpeg_progressive.cpp` backend, selected with `jpge::params::m_progressive`) true progressive SOF2 JPEG with the standard four scan groups. It supports grayscale and H1V1/H2V1/H2V2 [chroma subsampling](http://en.wikipedia.org/wiki/Chroma_subsampling) factors, [Libjpeg](http://en.wikipedia.org/wiki/Libjpeg)-compatible quality settings, and is reasonably fast with fairly low (typically less than 64KB) memory consumption for the baseline path. The core compression class consists of a small header plus `jpge.cpp` and the optional progressive scan writer, along with a couple optional higher-level helper/example functions. The current release supports both single pass [Huffman coding](http://en.wikipedia.org/wiki/Huffman_coding) and more efficient (but slower) two pass coding for baseline output, makes only a single dynamic memory allocation for the baseline MCU line buffer, and accepts 1/3/4-channel source images. Baseline and two-pass output remain byte-compatible with the original encoder; the progressive path keeps the same DCT/quantization and adds a coefficient cache described below.

The source distribution also includes an optional, completely stand-alone public domain (or Apache 2.0) JPEG decompression class with progressive image support in a single source file [jpgd.cpp](https://github.com/orian/jpeg-compressor/blob/master/jpgd.cpp). It supports both box and linear chroma upsampling, and grayscale or H1V1/H2V1/H1V2/H2V2 chroma upsampling factors. Unlike every other small JPEG decompressor I've seen, this decompressor has been fuzz tested using zzuf and afl, making it resilent against crashing, overwriting memory, or bad memory reads when given accidently or purposely corrupted inputs. Also unlike many other small JPEG decompressors, jpgd.cpp does not require loading the entire image into memory, just single MCU rows at a time (even when doing linear chroma upsampling). This property makes the decompressor useful on small 32-bit microcontrollers.

The source distribution includes a sample VS2019 Win32/x64 solution and CMakeLists.txt file for compilation with gcc/clang.

Thanks to Alex Evans for adding several features to jpge (see a [smaller jpg encoder](http://altdevblogaday.org/2011/04/06/a-smaller-jpg-encoder/)).

## Basic Usage (Compression)

Include [jpge.h](https://github.com/orian/jpeg-compressor/blob/master/jpge.h) and call one of these helper functions in the "jpge" namespace:
``` cpp
// Writes JPEG image to a file. 
// num_channels must be 1 (Y), 3 (RGB), or 4 (RGBA), image pitch must be width*num_channels.
bool compress_image_to_jpeg_file(const char *pFilename, int width, int height, int num_channels, 
                                 const uint8 *pImage_data, const params &comp_params = params());

// Writes JPEG image to memory buffer. 
// On entry, buf_size is the size of the output buffer pointed at by pBuf, which should be at least ~1024 bytes. 
// If return value is true, buf_size will be set to the size of the compressed data.
bool compress_image_to_jpeg_file_in_memory(void *pBuf, int &buf_size, int width, int height, int num_channels, 
                                           const uint8 *pImage_data, const params &comp_params = params());
```
See [tga2jpg.cpp](https://github.com/orian/jpeg-compressor/blob/master/tga2jpg.cpp) for an example usage. This example uses Sean Barrett's [stb_image.c](http://www.nothings.org/stb_image.c) module to load image files.

You can also call the `jpge::jpeg_encoder class` directly if you need more control over the image source or how/where the output stream is written.

## Progressive JPEG output

Set `jpge::params::m_progressive` to `true` to emit a progressive (SOF2, marker `0xC2`) JPEG instead of the default baseline (SOF0) stream. The switch is wired through all three entry points — the file helper, the memory helper, and the `jpge::jpeg_encoder` scanline API:

``` cpp
#include "jpge.h"

jpge::params p;
p.m_quality     = 85;                 // same quality/quantization path as baseline
p.m_subsampling = jpge::H2V2;         // Y_ONLY, H1V1, H2V1 or H2V2 are all supported
p.m_progressive = true;               // default is false (baseline SOF0, unchanged bytes)

// Memory entry point:
std::vector<jpge::uint8> dst(width * height * 3 + 64 * 1024);
int dst_size = (int)dst.size();
bool ok = jpge::compress_image_to_jpeg_file_in_memory(
              dst.data(), dst_size, width, height, /*num_channels=*/3,
              source_rgb, p);
dst.resize(dst_size);

// File entry point:
ok = jpge::compress_image_to_jpeg_file("out.jpg", width, height, 3, source_rgb, p);

// Scanline entry point (one submission pass; get_total_passes() returns 1):
jpge::output_stream* out = /* your stream, e.g. jpge::memory_stream */;
jpge::jpeg_encoder enc;
if (!enc.init(out, width, height, 3, p)) { /* invalid params / OOM */ }
for (int y = 0; y < height; ++y)
    enc.process_scanline(source_rgb + y * width * 3);
enc.process_scanline(NULL);   // writes all progressive scans here
enc.deinit();
```

The progressive stream always uses the fixed scan order required by the encoder:

1. one interleaved DC first scan for all components (`Ss=0, Se=0, Ah=0, Al=1`);
2. one AC first scan (`Ss=1, Se=63, Ah=0, Al=1`) per component;
3. one interleaved DC refinement scan (`Ah=1, Al=0`) for all components;
4. one AC refinement scan (`Ah=1, Al=0`) per component.

Each SOS carries matching component/table selectors, the file has exactly one EOI, and the Huffman tables are generated from the actual scan symbols (including the EOBRUN/ZRL symbols the stock baseline AC tables do not contain). EOBRUN runs accumulate across adjacent blocks, refinement correction bits follow the canonical run/new-significant traversal, and odd-size images with 4:2:0 keep the MCU edge-padding blocks distinct from the per-component non-interleaved block grids.

Progressive mode reuses the original color conversion, chroma downsampling, edge extension, forward DCT and quantization unchanged, so the reconstructed coefficients (and the decoded RGB) match the baseline output for the same parameters. It is a single-pass mode: `m_progressive` together with `m_two_pass_flag` makes `init()` fail explicitly. The source image is submitted exactly once — after all scanlines and the `NULL` terminator the complete progressive file is written.

### Coefficient cache / memory notes

Unlike the baseline path, which entropy-codes each block as soon as its scanline MCU row is processed, the progressive writer needs every quantized block before it can emit the multi-scan file and build the scan Huffman tables. The encoder therefore caches **only the quantized whole-image coefficients**: one `int16[64]` (JPEG zigzag/spectral order, DC first) per 8×8 block per component, i.e. roughly 128 bytes of coefficient storage per block plus the per-component block grids. It never stores a copy of the source RGB and never invokes a second encoder over the original image. The cache allocation sizes are computed with 64-bit multiply-add overflow checks, and all cache/table memory is released by `jpeg_encoder::deinit()` (and by the destructor). The progressive implementation lives in `jpeg_progressive.cpp` with its internal header `jpeg_progressive.h` and is built by the CMake project, the Visual Studio project, and the `devcheck/build.sh` helper used by the checks.

`tests/progressive.cpp` (run via `bash devcheck/target.sh`) independently parses DHT/SOS and the entropy stream, reconstructs every scan's quantized coefficients, compares them block-by-block against a baseline stream encoded with `m_progressive = false`, and verifies both streams decode to identical RGB with the in-repo `jpgd` decoder across the four sampling modes, odd sizes, negative odd DC, zero-to-significant AC, refinement correction bits, ZRL/EOBRUN adjacency and long zero-block runs.

## Basic Usage (Decompression)

Note: I suggest new projects use [stb_image_wuffs](https://github.com/richgel999/stb_image_wuffs/) for secure image decompression. jpgd is legacy code.

Include [jpgd.h](https://github.com/orian/jpeg-compressor/blob/master/jpgd.h) and call one of these helper functions in the "jpgd" namespace:

``` cpp
// Loads a JPEG image from a memory buffer.
// req_comps can be 1 (grayscale), 3 (RGB), or 4 (RGBA).
// On return, width/height will be set to the image's dimensions, and actual_comps will be set 
// to either 1 (grayscale) or 3 (RGB).
unsigned char *decompress_jpeg_image_from_memory(const unsigned char *pSrc_data, int src_data_size, 
                                     int *width, int *height, int *actual_comps, int req_comps, uint32_t flags = 0);

// Loads a JPEG image from a file.
unsigned char *decompress_jpeg_image_from_file(const char *pSrc_filename, int *width, int *height, 
                                     int *actual_comps, int req_comps, uint32_t flags = 0);
```
Just like the compressor, for more control you can directly utilize the jpgd::jpeg_decompressor class, or call the decompress_jpeg_image_from_stream() function.

The optional flags are: 

`cFlagBoxChromaFiltering`: Uses much faster box filtering on the chroma components, but may lead to artifacts on some images

`cFlagDisableSIMD`: Do not use SSE2, even if it's been compiled in

Set the "JPGD_USE_SSE2" macro to 0 to completely disable SSE2 usage during compilation. By default, it's enabled (unless it's x86/x64 gcc and __SSE2__ is not defined).

jpgd supports a superset of JPEG features utilized by jpge, so it can decompress any file generated by jpge along with most (if not almost all) JPEG files you're likely to encounter in the wild. It supports progressive and baseline sequential JPEG image files and the H1V1, H2V1, H1V2, and H2V2 chroma subsampling factors.

## Testing

The `devcheck/` directory contains self-contained checks that need no image files, browser or external JPEG tools (everything is generated and decoded in-process with the bundled `jpgd` decoder):

  - `bash devcheck/baseline.sh` builds and runs `devcheck/baseline.cpp`, which encodes/decodes a generated 35×19 RGB image and checks the baseline SOF0 stream.
  - `bash devcheck/target.sh` builds the new `tests/progressive.cpp` suite (four fixed runner functions `case_scans`, `case_refinement`, `case_geometry`, `case_compatibility`) together with `devcheck/target_main.cpp` and the library, runs all four groups, and then re-runs the baseline check. The test independently parses DHT/SOS/entropy data, recovers per-scan quantized coefficients, compares them against a baseline stream read with `m_progressive = false`, and verifies identical `jpgd` RGB output plus byte-identical file/memory/scanline entry points.

The source distribution includes a simple example command line tool called "jpge.exe" (or jpge_x64.exe for Win64 systems) that converts images from any format that [stb_image.c](http://www.nothings.org/stb_image.c) supports (such as PNG, TGA, BMP, etc.) to baseline JPEG using the jpeg_encoder class. Its usage is:
  bin/jpge source_file.png destination_file.jpg quality_factor
Where quality_factor ranges from 1-100 (higher is better).

jpge.exe also includes a few other modes for exhaustive testing of the codec (-x option) and JPEG to TGA decompression (-d option) -- see the help text for more info.

## Licenses

The license of jpgd.cpp/.h and jpge.cpp/.h is either Public Domain or Apache 2.0. Choose whatever you want.

The license for the optional file jpgd_idct.h (and ONLY this file) is Copyright 2009 Intel Corporation:

``Permission is granted to use, copy, distribute and prepare derivative works of this
software for any purpose and without fee, provided, that the above copyright notice
and this statement appear in all copies.  Intel makes no representations about the
suitability of this software for any purpose.  THIS SOFTWARE IS PROVIDED "AS IS."
INTEL SPECIFICALLY DISCLAIMS ALL WARRANTIES, EXPRESS OR IMPLIED, AND ALL LIABILITY,
INCLUDING CONSEQUENTIAL AND OTHER INDIRECT DAMAGES, FOR THE USE OF THIS SOFTWARE,
INCLUDING LIABILITY FOR INFRINGEMENT OF ANY PROPRIETARY RIGHTS, AND INCLUDING THE
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE.  Intel does not
assume any responsibility for any errors which may appear in this software nor any
responsibility to update it.``

(Set JPGD_USE_SSE2 to 0 to completely disable usage of jpgd_idct.h.)

## Revisions

 - March 25, 2020 - Upgraded jpgd.cpp to latest version (fuzzed, linear chroma upsampling), added CMakeLists.txt, tested with clang/gcc under Linux, upgraded stb_image.h/stb_image_read.h to latest versions.
 - v1.04, May 20, 2012 - Fixed double `fclose()` bug in `cfile_stream::close()` reported by Owen Kaluza. (m_pFile should have been set to NULL here. Crap.) Also put jpge.cpp and jpgd.cpp through MSVC 2008's static code analysis and fixed every warning. They where all harmless things, but it's the [right thing to do](http://www.altdevblogaday.com/2011/12/24/static-code-analysis/).
 - v1.03, Apr. 16, 2011 - Added jpgd.cpp/.h (derived from my older [http://code.google.com/p/jpgd/](http://code.google.com/p/jpgd/) project), integrated changes from Alex Evans, added support for two pass compression, added more modes/options and timer to example command line app, lots of testing.
 - v1.02, Apr. 6, 2011 - Removed 2x2 ordered dither in the H2V1 chroma subsampling method jpeg_encoder::load_block_16_8_8(). (This was a last minute addition and there was actually a typo here - the dither rounding factor was 2 when it should have been 1. It turns out that chroma subsample dithering in the H2V1 case typically lowers PSNR even with the intended rounding factor, unlike H2V2.)
 - v1.01, Dec. 18, 2010 - Initial stable release

## History

This codec was originally written in C and 16-bit x86 asm way back in 1994 for a DOS image viewer. The primary reference was Pennebaker's and Mitchell's book [JPEG: Still Image Data Compression Standard](http://www.amazon.com/JPEG-Compression-Standard-Multimedia-Standards/dp/0442012721/). The original version supported a simple form of adaptive quantization, used a quantized DCT, and two pass Huffman coding. Around 2000 I ported it to C++, but I didn't really have the time to release it until now.

Note if you're generating texture mipmaps from loaded images, you may be interested in my [imageresampler](http://code.google.com/p/imageresampler/) project.

For any questions or problems with this code please contact Rich Geldreich at <richgel99 at gmail.com>. Here's my [twitter page](http://twitter.com/#!/richgel999).
