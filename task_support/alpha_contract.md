Capture integration is enabled by CANVAS_ITY_ALPHA_CAPTURE. Without this macro the original standalone header build must remain valid and must not require alpha_tape.cpp at link time. The independent alpha_tape API has no dependency on the macro.

Public namespace canvas_ity; alpha_tape.hpp must be self-contained and independent of canvas_ity.hpp.

    struct AlphaStats { size_t writes, shadow_writes, barrier_writes; };
    struct AlphaResult { std::vector<double> image, gradient; };
    class AlphaTape {
    public:
        AlphaTape();
        size_t width() const;
        size_t height() const;
        const std::vector<double>& parameters() const;
        AlphaStats stats() const;
        AlphaResult evaluate(const std::vector<double>& parameters,
                             const std::vector<double>& output_adjoint) const;
        void save(std::ostream&) const;
        static AlphaTape load(std::istream&);
    };

    // canvas public methods:
    bool begin_alpha_capture(const std::vector<double>& parameters);
    bool set_alpha_parameter(int index);
    bool end_alpha_capture(AlphaTape& output);

parameter_count <=65536, width/height <=4096 and pixel_count<=4194304 for capture/load. Empty parameter vector is legal. Default tape is empty (width=height=0, parameters empty, stats all0); it cannot be evaluated or serialized. evaluate bad length/nonfinite adjoint/nonfinite or outside [0,1] parameters throws std::invalid_argument; an empty tape does likewise. Stream failures and bad protocol throw std::runtime_error. Capture begin rejects invalid dimensions/values or active capture and leaves state unchanged. Index -1 means unbound; other indices valid only during capture and within parameter count. End with no active session leaves output unchanged. Captured geometry, paint, clipping, operator, and replacement bytes are constants. Binding overrides only the effective drawing alpha, never changes stored global_alpha. Alpha capture active state is not copied by save/restore. A restored out-of-range tag becomes -1. No outstanding canvas save object may own or finalize a tape. AlphaTape copies own immutable data or share immutable storage; source canvas destruction never invalidates it. No thread concurrency required.

Image and adjoint are row-major width*height*4 double components, order RGBA, linear premultiplied. Source color S is the recorded coverage*paint or filtered-shadow*shadow_color, BEFORE global alpha; clip v is separate. For each composite write, fore=a*S, back=B, op is the original enum integer. Run the library's mix_fore/mix_back rules, clamp blend.a=min(blend.a,1), then output=v*blend+(1-v)*B. Treat coverage/brush/clip and op branches as fixed; the alpha clamp is recomputed at new parameter values, derivative at equality is 0. Unbound a is its recorded constant; bound a=parameters[tag]. Capture/replay must retain unbound writes too. Clear records the original constant-alpha composite operation with no parameter edge; put records a replacement, not a Porter-Duff op. Stats writes counts all main+shadow+direct replacement pixel stores, shadow_writes the shadow subset, barrier_writes the put replacement subset. Capture writes that the production loops actually perform are counted, including source-transparent stores. Stats do not count save/restore or skipped coverage. evaluate/save/load never change stats. Main unsupported geometry isn't approximated: use existing production data only.

Binary format, no padding, little endian, IEEE754 binary64:
8 bytes ASCII ALPHATP1; uint32 width,height,parameter_count; uint64 record_count.
Then width*height*4 initial background doubles; parameter_count original parameter doubles.
Then record_count fixed 62-byte records:
uint8 kind (0=main composite,1=shadow composite,2=direct replacement);
uint64 pixel_index; uint8 operator; int32 parameter_tag; double constant_alpha;
double clip_visibility; four double source_RGBA.
For kinds0/1 operator must be one of {1,2,3,4,7,10,11,12,13,14,15}; tag=-1 or in range. For kind2 operator=0, tag=-1, constant_alpha=1, visibility=1, source is the replacement premultiplied color. pixel_index<width*height. All doubles finite; constant_alpha and clip_visibility in [0,1]. Source and background RGBA are any finite values: preserve signed bicubic overshoot and lighter RGB above1, without extra clamping or imposing RGB<=alpha. record_count and all size arithmetic must be checked before allocation; total bytes <=256 MiB. Truncation, wrong magic, tail bytes, overflow, zero dimensions, over limits, unknown enum/kind, invalid tag/pixel or noncanonical replacement fields throw. save writes this canonical format, validates limits, and signals stream failure. It need not atomically replace an external filename, since it accepts an ostream. load constructs a new tape and only returns after complete validation. gradients.txt contains exactly parameter_count whitespace-separated decimal numbers, no labels, generated for evaluate(tape.parameters(),ones).

The independent example must not include canvas_ity.hpp or link a rendering translation unit. Both PPM files are P6 with no comments, maxval255, positive dimensions matching capture, exactly w*h*3 bytes. Source and replay images may use their own documented linear-to-sRGB display mapping, but derive their pixels from real captured/replayed image values. The target checks magic, finite results, dimensions, nonempty/nonuniform PPM bytes and exact gradient agreement with an independent fixed consumer. Clear generated artifacts before each run.
