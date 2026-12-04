# y262

y262 is a mpeg-1/2 video encoder

# features
* MPEG-1/2 video output as a raw bitstream
* 420, 422 and 444 chroma format
* All modes for frame pictures, including interlaced
* Multipass bitrate control, do as many passes as you want
* Adaptive quantization, yeah that variance based stuff
* Psyrd, but it does not work good for mpeg2
* Good picture quality, as far as i can tell
* Slice based threading

# Sadly missing
* Field pictures
* Dual prime
* Frame Threading

# How to build
You need cmake.
You need a C compiler supported by cmake.
You need the yasm assembler. cmake will look for it.

In the root directory of the y262 directory it should be as simple as:
```bash
mkdir build
cd build
cmake -G "Visual Studio 16 2019" -A x64 ..
```
You probably need to replace the generator and architecture with what you have.
Then build !


# Running y262
-- Running y262 --
Once you have your executable you can run the encoder without arguments to get a list of possible parameters.

Sample output:
```
        y262app -in <yuv> -size <width> <height> -out <m2vout>

        -frames <number>    : number of frames to encode, 0 for all
        -threads <on> <cnt> :  threading enabled and number of concurrent slices
        -profile <profile>  :  simple, main, high or 422 profile
        -level <level>      :  low main high1440 high 422main or 422high level
        -chromaf            :  chroma format, 420, 422 or 444
        -rec <reconfile>    :  write reconstructed frames to <reconfile>
        -rcmode <pass>      :  0 = CQ, 1 = 1st pass, 2 = subsequent pass
        -mpin <statsfile>   :  stats file of previous pass
        -mpout <statsfile>  :  output stats file of current pass
        -bitrate <kbps>     :  average bitrate
        -vbvrate <kbps>     :  maximum bitrate
        -vbv <kbps>         :  video buffer size
        -quant <quantizer>  :  quantizer for CQ
        -interlaced         :  enable field macroblock modes
        -bff                :  first input frame is bottom field first
        -pulldown_frcode <num>:frame rate code to pull input up to
        -quality <number>   :  encoder complexity, negative faster, positive slower
        -frcode <number>    :  frame rate code, see mpeg2 spec
        -arinfo <number>    :  aspect ratio information, see mpeg2 spec
        -qscale0            :  use more linear qscale type
        -nump <number>      :  number of p frames between i frames
        -numb <number>      :  number of b frames between i/p frames
        -closedgop          :  bframes after i frames use only backwards prediction
        -noaq               :  disable variance based quantizer modulation
        -psyrd <number>     :  psy rd strength
        -avamat6            :  use avamat6 quantization matrices
        -flatmat            :  use flat quantization matrices <for high rate>
        -intramat <textfile>:  use the 64 numbers in the file as intra matrix
        -intermat <textfile>:  use the 64 numbers in the file as inter matrix
        -videoformat <fmt>  :  pal, secam, ntsc, 709 or unknown
        -mpeg1              :  output mpeg1 instead mpeg2, constraints apply
```

Notes about -in, you can specify "-" if you want to pipe the yuv into the application. The yuv format of the input should match -chromaf.
It can also be in .y4m format. Settings detected in a .y4m can be overridden by giving the specific option after -in.
So for example "-in foreman_cif.yuv -frcode 1" will override the 25Hz from the foreman_cif.y4m with 23.976024Hz. Mpeg2 limitations apply.


Example: So to encode something you call it like so:

./y262app -in my_NTSC_video.yuv -size 720 480 -profile main -level high -rcmode 1 -mpout test.stats -bitrate
3000 -vbvrate 6000 -vbv 6000 -quality 0 -frcode 2 -pulldown_frcode 4 -arinfo 2 -nump 4 -numb 2 -out test_p1.m2v
-videoformat ntsc -interlaced

This will encode the 420 raw yuv file my_NTSC_video.yuv with the dimensions 720x480, signaling main profile at
high level. It is the first pass and multipass data is written to the file test.stats for subsequent passes.
It is encoded with an average bitrate of 3 Mbit and a maximum video rate of 6Mbit, using 6Mbit video buffer.
The encode is done at the default quality/speed tradeoff of 0 ( The -quality parameter roughly takes values from
around -50 to 50 ).
The framerate of the input is 24fps and the sequence is encoded at 29.97 fps, which will result in aprox. 3:2
pulldown in the resulting file. Aspect ratio is set to 4:3. The encoder will place 4 P frames between keyframes
and between the frames of the so resulting IPPPPI sequence 2 B Frames each ( IBBPBBPBBPBBPBBIBB.. ). The
elementary stream is written to test_p1.m2v. The video format and colorspace parameters are written out to
specify ntsc. Field macroblock modes are enabled, slowing things down a lot for a slight coding gain.

Possible -frcode and -pulldown_frcode ( frame rate ) values
```
1: ( 24000 / 1001 ) fps
2: 24 fps
3: 25 fps
4: ( 30000 / 1001 ) fps
5: 30 fps
6: 50 fps
7: ( 60000 / 1001 ) fps
8: 60 fps
```

Possible -arinfo ( aspect ratio ) values:
```
1: 1:1
2: 4:3
3: 16:9
4: 2.21:1
```

Possible -arinfo ( pixel aspect ratio ) values for -mpeg1:
```
1: 1.0
2: 0.6735
3: 0.7031
4: 0.7615
5: 0.8055
6: 0.8437
7: 0.8935
8: 0.9375
9: 0.9815
10: 1.0255
11: 1.0695
12: 1.1250
13: 1.1575
14: 1.2015
```

# Notes

This is an offline encoder. It may do some retries on bitrate control failure to prevent bad quality or video buffer violations. So on complex content it may slow down quite a lot. This is also the main reason for missing frame threading.


# Field picture pair mode (`b_field_picture_pairs`)

The legacy path emits one MPEG-2 **frame picture** per input (picture_structure = frame, with field DCT / field motion inside the frame macroblocks). The optional field-pair mode instead turns every submitted interlaced frame into **two real MPEG-2 field pictures**, i.e. two picture start codes and two picture coding extensions with `picture_structure = TOP_FIELD (1)` / `BOTTOM_FIELD (2)`. The sequence header still describes the full frame dimensions and frame rate; the coded height must be a multiple of 32 so that each field has an integer macroblock grid.

Enable it by setting `y262_configuration_t.b_field_picture_pairs = 1` (the new field sits at the end of the configuration struct and defaults to 0, so all old callers keep the original behavior). The mode is intentionally restricted to the configuration exercised by the task:

- MPEG-2 (`b_mpeg1 == 0`), 8-bit 4:2:0 (`i_coded_chroma_format == Y262_CHROMA_FORMAT_420`);
- `b_interlaced == 1`;
- constant quality (`i_rcmode == BITRATE_CONTROL_CQ`);
- single threaded (`i_multithreading == 0`);
- no B frames (`i_bframes == 0`), no pulldown (`i_pulldown_frame_rate_code == 0`);
- variance AQ off (`b_variance_aq == 0`) and CBR padding off (`b_cbr_padding == 0`).

Any other value of `b_field_picture_pairs` (only 0/1 are accepted) or any out-of-scope setting makes `y262_initialize()` return the new `Y262_INIT_ERROR_FIELD_PAIRS` (-31) before encoder state is used. The old error codes and the frame-mode stream/callbacks are unchanged.

## Input chroma field organization

Every `y262_push_input_picture()` call still submits the **complete-size three planes** of one frame (`i_coded_width * i_coded_height` luma and `(w/2)*(h/2)` Cb/Cr) with `i_frame_structure = Y262_INPUT_PICTURE_FRAME_INTERLACED`. Progressive or progressive-repeat submissions are rejected with `Y262_PUSH_INPUT_ERR_ARG` and do not advance the input sequence or touch references; retrying with a legal frame then produces exactly the same result as an instance that never received the bad call.

The two fields are extracted by parity rows, applying the same rule to **every plane** (including chroma; there is no per-line chroma resampling):

```
field parity p (0 = even frame rows / top, 1 = odd / bottom):
    field row r of plane P  <-  original plane P row (2*r + p)
```

For 4:2:0 the chroma plane has `H/2` rows, so each chroma field has `H/4` rows sampled from chroma rows `2r+p`; the two chroma fields weave back to the original chroma plane with the same parity rule. Field order follows `b_top_field_first`: with it set, field 0 is TOP (structure 1) and field 1 is BOTTOM (structure 2); with it clear the order is BOTTOM then TOP. Both field pictures of a pair share one `temporal_reference`; `repeat_first_field` is always 0, field pictures never carry `dct_type`, and only legal field motion syntax (2-bit `motion_type = MT_FIELD`, one `field_select`, one 16x16 field vector with integer/half-pel search and per-MB intra choice) is emitted.

## When references become available

Reference management is pair oriented:

- A pair starting a GOP (first frame of the stream or `y262_input_picture_t.b_start_new_gop`) is encoded as **I/P**: the first field is an intra field, the second is a P field. Every other pair is **P/P**. `b_start_new_gop` applies to the whole pair and re-emits the sequence/extension/display headers and the GOP header once, attributed to the first field.
- The first field of a pair may only reference fields of the **previous complete pair** (both parities are legal `field_select` candidates).
- The second field additionally may predict the **just reconstructed first field of the same input** (selected with the opposite parity `field_select`, which the decoder resolves to the current frame's already decoded first field).
- The previous pair's two field buffers are never overwritten while the new pair is being built: two pair slots alternate, and a slot is reused only after the whole new pair (both fields) has been encoded and committed.
- Slice start, DC prediction and motion predictor are reset per field slice; each field has only half-height macroblock rows and slice numbers start at the field's first row (`0x01 + field_mb_row`).

The implementation reuses the proven y262 toolbox (DCT/IDCT, quantization, motion compensation, SAD/SATD and the MPEG-2 VLC writers) through a new internal module `src/y262/fieldpair.c`; no new public observation API is added to `y262api.h`. A read-only per-MB reference-identity/clock observation helper is declared in the internal `src/y262/fieldpair.h` and used by the test build to cross-check its own bitstream parser.

## Callback numbering and output

For each accepted input frame the encoder emits exactly **one** `Y262_RESULT_RECON` callback containing a full-height three-plane image with the two reconstructed fields woven back by the original parity rows. Its `i_pon` is the frame number passed to `y262_push_input_picture()`; its `i_don` is the **second field's** decode order (`2*frame + 1`); `i_frame_type` is the first field's type (`Y262_PICTURE_CODING_TYPE_I` for a GOP-start pair, `P` otherwise). The two half fields are never delivered as two recon callbacks.

Bitstream (`Y262_RESULT_BITSTREAM`) callbacks carry the same input `i_pon` for both fields of a frame and `i_don` equal to the actual field encode order from 0 (`2*f` for the first field, `2*f+1` for the second). All bit consumption of both fields is counted in the stream; one input advances exactly one original frame period (the GOP timecode/clock advances once per pair, never per field). User data at each configured location is emitted exactly once, on the first field of the frame that supplied it; sequence/GOP headers are not re-sent at the second field. `y262_push_input_picture(enc, NULL, ...)` flushes the last complete pair and returns `Y262_PUSH_INPUT_FLUSHED`; pushing a picture after flush keeps returning `Y262_PUSH_INPUT_ERR_STATE` as in the legacy API.

## Tests and example

- `bash task_support/run.sh target` builds the library, compiles `task_support/driver.c` + `tests/field_pair_cases.c` and runs the `structure` / `reference` / `contract` case groups (registered through `task_cases`/`task_case_count` in `task_support/check.h`). The tests parse the output headers and actual macroblock motion themselves, verify field pairs, reference selection and slice counts, and decode with the installed `ffmpeg` for pixel-by-pixel comparison against the encoder's woven reconstruction (fixed low-amplitude texture: every byte within absolute difference 3; the ordinary frame mode keeps its own byte-wise comparison).
- `bash task_support/demo.sh` builds and runs `examples/field_pair_demo.c`, writes `.task-build/field-pairs.m2v` and `.task-build/field-pairs-recon.yuv`, checks for exactly 16 legal field headers and 8 full reconstructions, and runs `task_support/field_output_check` plus an ffmpeg decode pixel comparison. On success it prints `FIELD_PAIR_DEMO pairs=8 fields=16`.
- `bash task_support/run.sh baseline` builds and runs the original frame-mode baseline (`task_support/baseline.c`), whose parameters, stream and callbacks are unchanged.


Patent situation regarding Mpeg2 you best check with the [MPEG LA](https://www.mpegla.com) or ask your legal department.