// Offline regression for Spc_Dsp echo ring behavior.
//
// The vectors are generated here: a 64 KiB RAM image and a 128-byte register
// image.  No ROM is used and no voice ever produces output (all voices are
// muted); the only signal in the echo buffer is the echo feedback path itself.
//
// An independent reference follows the echo ring at the DSP's 32-clock output
// tick.  It only looks at the public register values and at the RAM image; it
// never touches Spc_Dsp's private state or implementation tables.

#include "task_support/check.h"
#include "gme/Spc_Dsp.h"

#include <stdint.h>
#include <string.h>

namespace {

enum { ram_size = 65536, reg_count = 128, frames_max = 2400 };

// Scratch RAM image shared between run_scenario() and the golden diagnostic.
uint8_t regression_last_ram[ram_size];
int regression_first_l;
int regression_first_r;

// ---------------------------------------------------------------------------
// Synthetic RAM / register images.
// ---------------------------------------------------------------------------

// The FIR coefficient magnitudes sum to 254 (< 256), so neither the FIR
// accumulator nor (accumulator * efb) can overflow int.  Coefficient 7 is the
// largest weight: it must multiply the newest echo frame.  The negative
// coefficients also exercise signed products and arithmetic right shifts.
int const fir_coeffs[8] = { 1, -2, 4, -8, 16, -32, 64, 127 };

static void put_le16(uint8_t* p, int value)
{
    uint16_t v = (uint16_t) value;
    p[0] = (uint8_t) (v & 0xFF);
    p[1] = (uint8_t) (v >> 8);
}

static int get_le16s(uint8_t const* p)
{
    return (int) (int16_t) (uint16_t) (p[0] | (p[1] << 8));
}

// Fill all 64 KiB with 4-byte echo frames: left and right are always distinct,
// both signs occur in runs of eight frames (so the FIR taps see coherent
// blocks), and every frame is 4-byte aligned just like the DSP's echo pointer.
static void generate_ram(uint8_t* ram)
{
    for (int word = 0; word < ram_size / 4; ++word)
    {
        int sign = ((word / 8) & 1) ? -1 : 1;
        int magnitude = 20000 + (word * 37) % 10000;
        int l = sign * magnitude;
        int r = sign * (magnitude - 1);
        put_le16(ram + word * 4 + 0, l);
        put_le16(ram + word * 4 + 2, r);
    }
}

static void base_regs(uint8_t* regs, int esa, int edl, int flg)
{
    memset(regs, 0, reg_count);
    regs[Spc_Dsp::r_evoll] = 0x40;   // 64
    regs[Spc_Dsp::r_evolr] = 0x30;   // 48, deliberately different
    regs[Spc_Dsp::r_efb]   = 0x7F;   // large feedback, exercises saturation
    regs[Spc_Dsp::r_flg]   = (uint8_t) flg;
    regs[Spc_Dsp::r_esa]   = (uint8_t) esa;
    regs[Spc_Dsp::r_edl]   = (uint8_t) edl;
    for (int i = 0; i < 8; ++i)
        regs[Spc_Dsp::r_fir + i * 0x10] = (uint8_t) fir_coeffs[i];
}

// ---------------------------------------------------------------------------
// Scenario description.
// ---------------------------------------------------------------------------

struct Event
{
    int frame;  // event is applied before this output frame is produced
    int reg;
    int value;
};

struct Scenario
{
    Scenario() : frames(0), event_count(0) { memset(ram0, 0, sizeof ram0); memset(regs, 0, sizeof regs); }
    uint8_t ram0[ram_size];
    uint8_t regs[reg_count];
    Event   events[32];
    int     frames;
    int     event_count;
};

static void add_event(Scenario& s, int frame, int reg, int value)
{
    Event& e = s.events[s.event_count++];
    e.frame = frame;
    e.reg   = reg;
    e.value = value;
}

// ---------------------------------------------------------------------------
// Independent echo reference.
// ---------------------------------------------------------------------------

struct Stats
{
    Stats() : writes(0), suppressed_writes(0), suppressed_would_change(0),
              muted_nonzero(0), clamps(0), negative_writes(0),
              wrap_ffff_to_zero(0), writes_at_fffc(0), writes_at_zero(0) {}
    long long writes;
    long long suppressed_writes;
    long long suppressed_would_change;
    long long muted_nonzero;
    long long clamps;
    long long negative_writes;
    int       wrap_ffff_to_zero;
    int       writes_at_fffc;  // echo frames whose 4 bytes touch 0xFFFF
    int       writes_at_zero;  // echo frames that continue at 0x0000
};

static int clamp16(int v, Stats& st)
{
    if ((int16_t) v != v)
    {
        ++st.clamps;
        v = (v >> 31) ^ 0x7FFF;
    }
    return v;
}

class EchoRef
{
public:
    void init(Scenario const& s)
    {
        memcpy(ram, s.ram0, ram_size);
        memcpy(regs, s.regs, reg_count);
        echo_offset = 0;
        echo_length = 0;
        for (int i = 0; i < 8; ++i)
        {
            hist[i][0] = 0;
            hist[i][1] = 0;
        }
        last_addr = -1;
        stats = Stats();
    }

    void write_reg(int reg, int value) { regs[reg] = (uint8_t) value; }

    // One DSP output tick (32 clocks).  Returns PCM exactly as the production
    // DSP would after the (all-muted) voices and echo path.
    void step(int& out_l, int& out_r)
    {
        int esa = regs[Spc_Dsp::r_esa];
        int addr = (esa * 0x100 + echo_offset) & 0xFFFF;

        // EDL is latched only when the ring offset comes back to zero.
        if (!echo_offset)
            echo_length = (regs[Spc_Dsp::r_edl] & 0x0F) * 0x800;

        if (last_addr == 0xFFFC && addr == 0)
            ++stats.wrap_ffff_to_zero;
        last_addr = addr;
        if (addr == 0xFFFC) ++stats.writes_at_fffc;
        if (addr == 0)      ++stats.writes_at_zero;

        echo_offset += 4;
        if (echo_offset >= echo_length)
            echo_offset = 0;

        // Two signed little-endian 16-bit samples.
        int in_l = get_le16s(ram + addr + 0);
        int in_r = get_le16s(ram + addr + 2);

        // Eight-frame FIR.  After the shift hist[0] is the oldest frame,
        // hist[7] the current one; coefficient 7 is applied to hist[7].
        for (int i = 0; i < 7; ++i)
        {
            hist[i][0] = hist[i + 1][0];
            hist[i][1] = hist[i + 1][1];
        }
        hist[7][0] = in_l;
        hist[7][1] = in_r;

        int echo_in_l = hist[7][0] * (int) (int8_t) regs[Spc_Dsp::r_fir + 7 * 0x10];
        int echo_in_r = hist[7][1] * (int) (int8_t) regs[Spc_Dsp::r_fir + 7 * 0x10];
        for (int i = 0; i < 7; ++i)
        {
            int c = (int) (int8_t) regs[Spc_Dsp::r_fir + i * 0x10];
            echo_in_l += hist[i][0] * c;
            echo_in_r += hist[i][1] * c;
        }

        // Voices are muted, so their echo contribution is zero.  Feedback is
        // written in the original fixed-point units.
        int efb = (int) (int8_t) regs[Spc_Dsp::r_efb];
        int const voice_echo_l = 0;  // every voice is muted
        int const voice_echo_r = 0;
        int wl = clamp16((voice_echo_l >> 7) + ((echo_in_l * efb) >> 14), stats);
        int wr = clamp16((voice_echo_r >> 7) + ((echo_in_r * efb) >> 14), stats);
        if (wl < 0 || wr < 0)
            ++stats.negative_writes;

        if (!(regs[Spc_Dsp::r_flg] & 0x20))
        {
            put_le16(ram + addr + 0, wl);
            put_le16(ram + addr + 2, wr);
            ++stats.writes;
        }
        else
        {
            ++stats.suppressed_writes;
            // The vector must actually be able to tell the gate apart.
            if (get_le16s(ram + addr + 0) != wl || get_le16s(ram + addr + 2) != wr)
                ++stats.suppressed_would_change;
        }

        int l = clamp16((echo_in_l * (int) (int8_t) regs[Spc_Dsp::r_evoll]) >> 14, stats);
        int r = clamp16((echo_in_r * (int) (int8_t) regs[Spc_Dsp::r_evolr]) >> 14, stats);
        if ((regs[Spc_Dsp::r_flg] & 0x40))
        {
            if (l || r)
                ++stats.muted_nonzero;
            l = 0;
            r = 0;
        }
        out_l = l;
        out_r = r;
    }

    uint8_t ram[ram_size];
    uint8_t regs[reg_count];
    int     hist[8][2];
    int     echo_offset;
    int     echo_length;
    int     last_addr;
    Stats   stats;
};

// ---------------------------------------------------------------------------
// Run one scenario in production, comparing every output frame and the full
// RAM image with the independent reference.
// ---------------------------------------------------------------------------

enum ChunkMode { full_frame, short_blocks };

// FNV-1a over the final 64 KiB RAM image, used as a byte-exact golden value.
static uint64_t hash_ram(uint8_t const* p, int n)
{
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; ++i)
    {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static int run_scenario(Scenario const& sc, ChunkMode mode, Stats* stats_out)
{
    static Spc_Dsp::sample_t out_storage[2 * (frames_max + 1)];
    Spc_Dsp::sample_t* out = out_storage;
    memcpy(regression_last_ram, sc.ram0, ram_size);
    uint8_t* ram = regression_last_ram;

    Spc_Dsp dsp;
    dsp.init(ram);
    dsp.mute_voices(0xFF);          // all eight voices silent
    dsp.load(sc.regs);
    dsp.set_output(out, 2 * (sc.frames + 1)); // one spare frame avoids wrap

    EchoRef ref;
    ref.init(sc);

    int next_event = 0;
    for (int frame = 0; frame < sc.frames; ++frame)
    {
        while (next_event < sc.event_count && sc.events[next_event].frame == frame)
        {
            Event const& e = sc.events[next_event++];
            dsp.write(e.reg, e.value);
            ref.write_reg(e.reg, e.value);
        }

        int exp_l, exp_r;
        ref.step(exp_l, exp_r);
        if (frame == 0)
        {
            regression_first_l = exp_l;
            regression_first_r = exp_r;
        }

        if (mode == full_frame)
        {
            dsp.run(32);
        }
        else
        {
            // Same 32 clocks split into short blocks, one output frame.
            static int const chunks[] = { 1, 3, 5, 7, 16 };
            for (unsigned i = 0; i < sizeof chunks / sizeof chunks[0]; ++i)
                dsp.run(chunks[i]);
        }

        TASK_CHECK(dsp.sample_count() == 2 * (frame + 1));
        TASK_CHECK(out[frame * 2 + 0] == exp_l);
        TASK_CHECK(out[frame * 2 + 1] == exp_r);
        TASK_CHECK(memcmp(ram, ref.ram, ram_size) == 0);
    }

    if (stats_out)
        *stats_out = ref.stats;
    return 0;
}

static uint64_t last_ram_hash()
{
    return hash_ram(regression_last_ram, ram_size);
}

// Production-derived anchor values.  These are measured from the unmodified
// DSP and then frozen here so a matching-but-wrong independent reference
// cannot silently agree with a broken production block.
static int check_golden(int first_l, int first_r, uint64_t ram_hash)
{
    TASK_CHECK(regression_first_l == first_l);
    TASK_CHECK(regression_first_r == first_r);
    TASK_CHECK(last_ram_hash() == ram_hash);
    return 0;
}

// Compare the short-block and full-frame executions of the same event list.
static int run_both_modes(Scenario const& sc, Stats* stats)
{
    TASK_CHECK(run_scenario(sc, full_frame, stats) == 0);
    int first_l = regression_first_l;
    int first_r = regression_first_r;
    uint64_t full_hash = last_ram_hash();
    TASK_CHECK(run_scenario(sc, short_blocks, 0) == 0);
    TASK_CHECK(regression_first_l == first_l && regression_first_r == first_r);
    TASK_CHECK(last_ram_hash() == full_hash);
    return 0;
}

// A quick property check on the generated echo image.
static int check_vector_properties(Scenario const& sc)
{
    int pos = 0, neg = 0, differ = 0;
    for (int word = 0; word < ram_size / 4; ++word)
    {
        int l = get_le16s(sc.ram0 + word * 4);
        int r = get_le16s(sc.ram0 + word * 4 + 2);
        if (l > 0 && r > 0) ++pos;
        if (l < 0 && r < 0) ++neg;
        if (l != r) ++differ;
    }
    TASK_CHECK(pos > 1000);
    TASK_CHECK(neg > 1000);
    TASK_CHECK(differ == ram_size / 4);
    return 0;
}

// ---------------------------------------------------------------------------
// Case 1: a complete EDL=1 ring, no register changes.
// ---------------------------------------------------------------------------
static Scenario make_full_ring()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0x20, 1, 0);
    s.frames = 512;  // 512 frames = 2048 bytes = one complete EDL=1 ring
    return s;
}

static int case_fir_full_ring()
{
    Scenario s = make_full_ring();
    TASK_CHECK(check_vector_properties(s) == 0);

    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(12787, 9590, 0x68525706a395a3fdull) == 0);
    TASK_CHECK(st.writes > 400);
    TASK_CHECK(st.negative_writes > 0 && st.clamps > 0);
    return 0;
}

// ---------------------------------------------------------------------------
// Case 2: EDL changed before the ring head; it must latch only at offset 0.
// ---------------------------------------------------------------------------
static Scenario make_edl_mid_ring()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0x20, 1, 0);
    add_event(s, 300, Spc_Dsp::r_edl, 3);   // 300 * 4 = 1200, not offset 0
    s.frames = 2100;                        // EDL=3 ring is 1536 frames
    return s;
}

static int case_edl_latch_mid_ring()
{
    Scenario s = make_edl_mid_ring();
    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(12787, 9590, 0x2a02d84914d02abdull) == 0);
    TASK_CHECK(st.writes > 1000);
    // Old ring must have completed (offset returned to zero) before latching.
    // If EDL were latched immediately, frame 301 onward would use a different
    // ring length and the RAM comparisons above would fail numerically.
    return 0;
}

// ---------------------------------------------------------------------------
// Case 3: ESA changed alone, including a 16-bit address wrap 0xFFFC -> 0x0000.
// ---------------------------------------------------------------------------
static Scenario make_esa_mid_ring()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0x20, 1, 0);
    // At frame 63 the ring offset is 0xFC.  Base 0xFF00 + 0xFC = 0xFFFFC,
    // so this frame reads/writes 0xFFFC..0xFFFF and the next is 0x0000.
    add_event(s, 63,  Spc_Dsp::r_esa, 0xFF);
    add_event(s, 400, Spc_Dsp::r_esa, 0x80);
    s.frames = 800;
    return s;
}

static int case_esa_change_mid_ring()
{
    Scenario s = make_esa_mid_ring();
    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(12787, 9590, 0x84b1c0107c9a7276ull) == 0);
    TASK_CHECK(st.wrap_ffff_to_zero >= 1);
    TASK_CHECK(st.writes_at_fffc > 0 && st.writes_at_zero > 0);
    return 0;
}

// ---------------------------------------------------------------------------
// Case 4: large EDL ring whose byte addresses wrap through 0xFFFF to 0.
// ---------------------------------------------------------------------------
static Scenario make_wrap_edl15()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0xFF, 15, 0);   // base 0xFF00, length 0x7800
    s.frames = 200;                   // passes offsets 0xFC -> 0x100
    return s;
}

static int case_address_wrap_at_64k()
{
    Scenario s = make_wrap_edl15();
    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(11826, 8869, 0xd9afcbd3e3d22c42ull) == 0);
    TASK_CHECK(st.wrap_ffff_to_zero >= 1);
    return 0;
}

// ---------------------------------------------------------------------------
// Case 5: write-disable bit gates only RAM writeback.
// ---------------------------------------------------------------------------
static Scenario make_write_gate()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0x20, 1, 0);
    add_event(s, 100, Spc_Dsp::r_flg, 0x20);   // RAM writes disabled
    add_event(s, 300, Spc_Dsp::r_flg, 0x00);   // writes re-enabled
    s.frames = 720;
    return s;
}

static int case_write_disable_release()
{
    Scenario s = make_write_gate();
    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(12787, 9590, 0x5953ecc350ff5130ull) == 0);
    TASK_CHECK(st.suppressed_writes > 100);   // writes were actually suppressed
    TASK_CHECK(st.suppressed_would_change > 100); // and would have altered RAM
    TASK_CHECK(st.writes > 500);              // and later resumed
    // The per-frame RAM comparison proves that while disabled no byte at the
    // addressed location (or anywhere else) changed, and that the offset and
    // FIR history kept advancing: PCM continued to be produced.
    return 0;
}

// ---------------------------------------------------------------------------
// Case 6: output mute clears only PCM; feedback and history continue.
// ---------------------------------------------------------------------------
static Scenario make_mute_toggle()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0x20, 1, 0);
    add_event(s, 120, Spc_Dsp::r_flg, 0x40);   // output muted
    add_event(s, 300, Spc_Dsp::r_flg, 0x00);   // mute cancelled
    s.frames = 700;
    return s;
}

static int case_mute_preserves_echo_state()
{
    Scenario s = make_mute_toggle();
    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(12787, 9590, 0xd5aa0fe8922cb675ull) == 0);
    TASK_CHECK(st.muted_nonzero > 100);       // the mute really zeroed PCM
    TASK_CHECK(st.writes > 600);              // writes continued while muted
    // After unmuting, production PCM matches the reference again, proving the
    // FIR history and ring offset were preserved through mute.
    return 0;
}

// ---------------------------------------------------------------------------
// Case 7: one combined sequence: EDL change, ESA changes (with wrap), write
// disable/release, mute/cancel, all driven by the same event list in short and
// full-frame calls.
// ---------------------------------------------------------------------------
static Scenario make_combined()
{
    Scenario s;
    generate_ram(s.ram0);
    base_regs(s.regs, 0x20, 1, 0);
    add_event(s, 63,   Spc_Dsp::r_esa, 0xFF);  // address wrap 0xFFFC -> 0
    add_event(s, 300,  Spc_Dsp::r_edl, 3);     // mid-ring, latch at offset 0
    add_event(s, 400,  Spc_Dsp::r_esa, 0x80);  // ESA changed on its own
    add_event(s, 700,  Spc_Dsp::r_flg, 0x20);  // write-disable on
    add_event(s, 900,  Spc_Dsp::r_flg, 0x00);  // write-disable off
    add_event(s, 1000, Spc_Dsp::r_flg, 0x40);  // mute on
    add_event(s, 1150, Spc_Dsp::r_flg, 0x00);  // mute off
    s.frames = 2200;
    return s;
}

static int case_combined_controls()
{
    Scenario s = make_combined();
    Stats st;
    TASK_CHECK(run_both_modes(s, &st) == 0);
    TASK_CHECK(check_golden(12787, 9590, 0xffa91f2cf5a11076ull) == 0);
    TASK_CHECK(st.wrap_ffff_to_zero >= 1);
    TASK_CHECK(st.suppressed_writes > 100);
    TASK_CHECK(st.suppressed_would_change > 100);
    TASK_CHECK(st.muted_nonzero > 50);
    TASK_CHECK(st.clamps > 0);
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    { "SpcEchoRing", "fir_full_ring",              case_fir_full_ring },
    { "SpcEchoRing", "edl_latch_mid_ring",         case_edl_latch_mid_ring },
    { "SpcEchoRing", "esa_change_mid_ring",        case_esa_change_mid_ring },
    { "SpcEchoRing", "address_wrap_at_64k",        case_address_wrap_at_64k },
    { "SpcEchoRing", "write_disable_release",      case_write_disable_release },
    { "SpcEchoRing", "mute_preserves_echo_state",  case_mute_preserves_echo_state },
    { "SpcEchoRing", "combined_controls",          case_combined_controls },
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
