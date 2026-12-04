ProRes 4444 progressive alpha wire notes

The color coefficients retain the existing 10-bit representation. The alpha
plane is a separate unsigned channel; it is not DCT transformed. The stream
format version is 1, frame chroma_type is 3 and alpha_info is 2 for 16-bit alpha
(or 1 for 8-bit). In the existing frame header layout alpha_info is the low
nibble of byte 25. An 8-byte slice header contains qscale and unsigned 16-bit
Y, U and V byte lengths. Remaining slice bytes belong to alpha.

Alpha samples run across the slice rectangle in raster order, not in DCT block
order. Start each slice with the previous value equal to (1<<depth)-1. A delta
begins with a bit: 1 means read depth bits, 0 means read dbits bits, where dbits
is 7 for 16-bit alpha or 4 for 8-bit alpha. In the short form, the low bit is
the sign, and magnitude is (code+2)>>1. Add the signed delta modulo 1<<depth.
After each changed sample, a 1 continues with another delta. A 0 introduces a
repeat count: read 4 bits; a zero means read 11 additional bits as the count.
The count excludes the already emitted sample. Stop at the slice sample count.
Encoder implementations may leave terminal control bits that are not needed
once the pixel count is satisfied. Reject runs exceeding the rectangle or any
read exceeding the alpha byte region. 8-bit alpha expands by multiplication
with 257, without color conversion.

Sources: FFmpeg's independent ProRes implementation, read for wire contracts:
https://ffmpeg.org/doxygen/trunk/proresenc__kostya_8c_source.html
(get_alpha_data, put_alpha_diff, put_alpha_run, encode_alpha_plane)
https://ffmpeg.org/doxygen/trunk/proresdec2_8c_source.html
(unpack_alpha, decode_slice_alpha, decode_slice_thread).

Fixture normal.prores was generated with prores_ks from synthetic planar
160x32 data. Its alpha expands input ten-bit v as (v<<6)|(v>>4), so the expected
raw alpha is supplied independently as normal.alpha16le. Runtime needs no
FFmpeg. The fixture has two macroblock rows, each split into 8+2 macroblocks.

444 color order and external nonsymmetric control

For each 4:4:4 chroma macroblock, the four coefficient blocks are in TL, BL, TR, BR order. Preserve the Picture storage/crop conventions without reproducing a transposed quadrant layout. quad-color.prores is an independently encoded 16x16 normal frame. quad-color.yuv444p10le contains the input-derived Y,U,V planes as little-endian unsigned16 samples: Y512; raster quadrants U200/400/600/800 and V250/450/650/850. Runtime tests use the bundled bytes and Java only.
