// SPC echo-buffer regression checks (SpcEchoRing).
//
// These tests drive Spc_Dsp with synthesised 64 KiB RAM and register vectors
// (no game ROM) and compare it against an independent echo reference that
// models the documented DSP echo tick:
//
//   - one tick per 32 DSP clocks (one output frame)
//   - two signed little-endian 16-bit samples at (ESA * 0x100 + offset) & 0xFFFF
//   - EDL is latched only when the ring offset is zero; a new ESA takes effect
//     in the very tick it is written
//   - eight FIR taps, coefficient 7 multiplies the newest sample
//   - writeback uses the original fixed point units: signed shifts, 16-bit
//     saturation, and the feedback register
//
// The reference deliberately knows nothing about Spc_Dsp's private state or
// tables; it only uses the public register addresses and the PCM values the
// production block writes into the caller's output buffer.

#include "task_support/check.h"
#include "gme/Spc_Dsp.h"

#include <cstdint>
#include <cstring>

namespace {

enum {
	ram_size        = 65536,
	clocks_per_tick = 32,
	total_ticks     = 900,
	pcm_words       = total_ticks * 2
};

// Sum of |coefficient| is 198, comfortably below 256, so the FIR accumulator
// stays inside int range without relying on my implementation's overflow.
int const fir_coeff [8] = { 32, -8, 4, -2, 1, -16, 8, 127 };

int read_s16( uint8_t const* p )
{
	return (int16_t) (uint16_t) (p [0] | (p [1] << 8));
}

void write_s16( uint8_t* p, int v )
{
	p [0] = (uint8_t) (v & 0xFF);
	p [1] = (uint8_t) ((v >> 8) & 0xFF);
}

int clamp16( int v )
{
	if ( v > 32767 )
		return 32767;
	if ( v < -32768 )
		return -32768;
	return v;
}

void build_regs( uint8_t regs [Spc_Dsp::register_count] )
{
	memset( regs, 0, Spc_Dsp::register_count );
	regs [Spc_Dsp::r_esa]   = 0x20;
	regs [Spc_Dsp::r_edl]   = 1;
	regs [Spc_Dsp::r_flg]   = 0;
	regs [Spc_Dsp::r_efb]   = 0x7F;
	regs [Spc_Dsp::r_evoll] = 0x40;
	regs [Spc_Dsp::r_evolr] = 0x30;
	for ( int i = 0; i < 8; i++ )
		regs [Spc_Dsp::r_fir + i * 0x10] = (uint8_t) (int8_t) fir_coeff [i];
}

void build_ram( uint8_t ram [ram_size] )
{
	uint32_t state = 0x13579BDFu;
	for ( int frame = 0; frame < ram_size / 4; frame++ )
	{
		state = state * 1103515245u + 12345u;
		int l = (int) (int16_t) (uint16_t) (state >> 16);
		state = state * 1103515245u + 12345u;
		int r = (int) (int16_t) (uint16_t) (state >> 16);
		if ( l == r )
			r = (r == 32767) ? -32768 : r + 1;
		write_s16( &ram [frame * 4 + 0], l );
		write_s16( &ram [frame * 4 + 2], r );
	}

	// Make sure the first EDL=1 ring also exercises the saturating extremes.
	write_s16( &ram [0x2000], 0x7FFF );
	write_s16( &ram [0x2002], -0x8000 );
	write_s16( &ram [0x2004], -0x8000 );
	write_s16( &ram [0x2006], 0x7FFF );
}

struct Event {
	int tick;
	int addr;
	int data;
};

// Register events are applied just before the output frame with that index.
// The sequence covers a complete EDL=1 ring, an EDL change before the ring
// head, an ESA-only change, a 16-bit address wrap, write inhibit, output mute
// and unmute.
Event const events [] = {
	{ 300, Spc_Dsp::r_edl, 2    },  // changed while offset != 0
	{ 520, Spc_Dsp::r_esa, 0xFF },  // ESA alone; ring base 0xFF00
	{ 605, Spc_Dsp::r_flg, 0x20 },  // inhibit echo RAM writeback
	{ 605, Spc_Dsp::r_esa, 0x7E },  // ESA moves during inhibit
	{ 695, Spc_Dsp::r_flg, 0x00 },  // allow writeback again
	{ 735, Spc_Dsp::r_flg, 0x40 },  // mute PCM output only
	{ 735, Spc_Dsp::r_esa, 0xFD },  // ESA moves during mute
	{ 795, Spc_Dsp::r_flg, 0x00 }   // unmute
};
int const event_count = (int) (sizeof events / sizeof events [0]);

// Independent model of the echo ring. It keeps its own copy of RAM, the ring
// offset/length, and the eight-entry FIR history.
struct EchoReference {
	uint8_t regs [Spc_Dsp::register_count];
	uint8_t ram  [ram_size];

	int offset;
	int length;
	int hist [8] [2];

	int last_addr;
	int last_wrote;
	int last_l;
	int last_r;
	int writes;

	int out_l;
	int out_r;

	EchoReference( uint8_t const* initial_ram, uint8_t const* initial_regs )
	{
		memcpy( ram, initial_ram, sizeof ram );
		memcpy( regs, initial_regs, sizeof regs );
		offset = 0;
		length = 0;
		memset( hist, 0, sizeof hist );
		last_addr = 0;
		last_wrote = 0;
		last_l = last_r = 0;
		writes = 0;
		out_l = out_r = 0;
	}

	void write_reg( int addr, int data )
	{
		regs [addr] = (uint8_t) data;
	}

	void tick()
	{
		int esa = regs [Spc_Dsp::r_esa];
		int edl = regs [Spc_Dsp::r_edl];
		int addr = ((esa << 8) + offset) & 0xFFFF;

		// EDL is latched only on a fresh ring, using the value written since
		// the previous ring head. A new ESA never moves the ring offset.
		if ( !offset )
			length = (edl & 0x0F) * 0x800;

		last_addr = addr;
		int in_l = read_s16( &ram [addr] );
		int in_r = read_s16( &ram [(addr + 2) & 0xFFFF] );

		offset += 4;
		if ( offset >= length )
			offset = 0;

		// The current frame enters the history and coefficient 7 multiplies it;
		// older frames use coefficients 6 down to 0.
		for ( int i = 7; i > 0; i-- )
		{
			hist [i] [0] = hist [i - 1] [0];
			hist [i] [1] = hist [i - 1] [1];
		}
		hist [0] [0] = in_l;
		hist [0] [1] = in_r;

		int fir_l = 0;
		int fir_r = 0;
		for ( int age = 0; age < 8; age++ )
		{
			int coeff_index = (age == 0) ? 7 : 7 - age;
			int c = (int8_t) regs [Spc_Dsp::r_fir + coeff_index * 0x10];
			fir_l += hist [age] [0] * c;
			fir_r += hist [age] [1] * c;
		}

		int flg = regs [Spc_Dsp::r_flg];

		// Bit 5 (0x20) inhibits only the RAM writeback. All voices are muted,
		// so the only echo feedback term is the filtered echo input.
		last_wrote = !(flg & 0x20);
		if ( last_wrote )
		{
			int efb = (int8_t) regs [Spc_Dsp::r_efb];
			last_l = clamp16( (fir_l * efb) >> 14 );
			last_r = clamp16( (fir_r * efb) >> 14 );
			write_s16( &ram [addr], last_l );
			write_s16( &ram [(addr + 2) & 0xFFFF], last_r );
			writes++;
		}
		else
		{
			last_l = last_r = 0;
		}

		int evoll = (int8_t) regs [Spc_Dsp::r_evoll];
		int evolr = (int8_t) regs [Spc_Dsp::r_evolr];
		out_l = clamp16( (fir_l * evoll) >> 14 );
		out_r = clamp16( (fir_r * evolr) >> 14 );

		// Bit 6 (0x40) mutes only the PCM output; echo state keeps running.
		if ( flg & 0x40 )
			out_l = out_r = 0;
	}
};

struct TickCounters {
	int inhibit_nonzero;
	int mute_frames;
	int mute_writes;
	int after_mute_nonzero;
};

int check_tick( int tick, short const* pcm, EchoReference const& ref,
		TickCounters& counters )
{
	TASK_CHECK( pcm [tick * 2 + 0] == ref.out_l );
	TASK_CHECK( pcm [tick * 2 + 1] == ref.out_r );

	// Numeric landmarks for the scripted register events.
	if ( tick == 511 )
	{
		// One complete EDL=1 ring; the pending EDL=2 has not been latched yet.
		TASK_CHECK( ref.offset == 0x0000 );
		TASK_CHECK( ref.length == 0x0800 );
	}
	if ( tick == 512 )
	{
		// Ring head: the new EDL is latched here, not when it was written.
		TASK_CHECK( ref.offset == 0x0004 );
		TASK_CHECK( ref.length == 0x1000 );
	}
	if ( tick == 520 )
	{
		// ESA changed alone and takes effect immediately at the current offset.
		TASK_CHECK( ref.last_addr == 0xFF20 );
	}
	if ( tick == 575 )
	{
		// Last frame before the 16-bit address wrap.
		TASK_CHECK( ref.last_addr == 0xFFFC );
		TASK_CHECK( ref.last_wrote );
	}
	if ( tick == 576 )
	{
		// (0xFF00 + 0x100) & 0xFFFF == 0x0000.
		TASK_CHECK( ref.last_addr == 0x0000 );
		TASK_CHECK( ref.last_wrote );
	}
	if ( tick == 605 )
	{
		// First inhibited frame, after ESA moved to 0x7E on this same tick.
		TASK_CHECK( ref.last_addr == 0x7F74 );
		TASK_CHECK( !ref.last_wrote );
	}
	if ( tick == 694 )
	{
		// Last inhibited frame, just before the ESA change takes effect.
		TASK_CHECK( ref.last_addr == 0x80D8 );
		TASK_CHECK( !ref.last_wrote );
	}
	if ( tick == 695 )
	{
		// Writeback resumes at the exact next address; ESA stays 0x7E.
		TASK_CHECK( ref.last_addr == 0x80DC );
		TASK_CHECK( ref.last_wrote );
	}
	if ( tick == 734 )
	{
		TASK_CHECK( ref.last_addr == 0x8178 );
	}
	if ( tick == 735 )
	{
		// Mute is asserted on the same frame ESA changes to 0xFD00, which
		// wraps the ring base into low RAM.
		TASK_CHECK( ref.last_addr == 0x007C );
		TASK_CHECK( ref.last_wrote );
		TASK_CHECK( pcm [tick * 2 + 0] == 0 );
		TASK_CHECK( pcm [tick * 2 + 1] == 0 );
	}
	if ( tick == 794 )
	{
		TASK_CHECK( ref.last_addr == 0x0168 );
		TASK_CHECK( ref.last_wrote );
		TASK_CHECK( pcm [tick * 2 + 0] == 0 );
		TASK_CHECK( pcm [tick * 2 + 1] == 0 );
	}
	if ( tick == 795 )
	{
		// Unmute: same ring offset, same FIR history.
		TASK_CHECK( ref.last_addr == 0x016C );
		TASK_CHECK( ref.last_wrote );
	}

	// While write inhibit is set the PCM stream must keep running normally.
	if ( tick >= 605 && tick < 695 )
	{
		if ( ref.out_l || ref.out_r )
			counters.inhibit_nonzero++;
	}
	// While output mute is set PCM is exactly zero, but writeback continues.
	if ( tick >= 735 && tick < 795 )
	{
		counters.mute_frames++;
		TASK_CHECK( pcm [tick * 2 + 0] == 0 );
		TASK_CHECK( pcm [tick * 2 + 1] == 0 );
		if ( ref.last_wrote )
			counters.mute_writes++;
	}
	if ( tick >= 795 )
	{
		if ( ref.out_l || ref.out_r )
			counters.after_mute_nonzero++;
	}
	return 0;
}

enum DriveMode {
	drive_subframe,  // several calls per output frame, all shorter than 32 clocks
	drive_frame,     // exactly one run(32) per output frame
	drive_segment    // one run() for every whole register-event segment
};

int run_echo_sequence( DriveMode mode )
{
	uint8_t initial_ram [ram_size];
	uint8_t regs [Spc_Dsp::register_count];
	build_ram( initial_ram );
	build_regs( regs );

	uint8_t ram [ram_size];
	memcpy( ram, initial_ram, sizeof ram );

	Spc_Dsp dsp;
	dsp.init( ram );
	dsp.load( regs );
	dsp.mute_voices( 0xFF );  // every voice silent: only echo is audible

	short pcm [pcm_words];
	memset( pcm, 0, sizeof pcm );
	dsp.set_output( pcm, pcm_words );

	EchoReference ref( initial_ram, regs );
	TickCounters counters = { 0, 0, 0, 0 };

	uint8_t inhibit_snapshot [ram_size];
	memcpy( inhibit_snapshot, ram, sizeof ram );

	int next_event = 0;
	int tick = 0;
	while ( tick < total_ticks )
	{
		while ( next_event < event_count && events [next_event].tick == tick )
		{
			dsp.write( events [next_event].addr, events [next_event].data );
			ref.write_reg( events [next_event].addr, events [next_event].data );
			next_event++;
		}

		if ( tick == 605 )
			memcpy( inhibit_snapshot, ram, sizeof ram );

		int segment_end = (next_event < event_count)
			? events [next_event].tick : total_ticks;

		if ( mode == drive_segment )
		{
			dsp.run( (segment_end - tick) * clocks_per_tick );
			for ( ; tick < segment_end; tick++ )
			{
				ref.tick();
				if ( check_tick( tick, pcm, ref, counters ) )
					return 1;
			}
			TASK_CHECK( memcmp( ram, ref.ram, ram_size ) == 0 );
			if ( segment_end == 695 ) // just finished the inhibit segment
			{
				TASK_CHECK( memcmp( ram, inhibit_snapshot, ram_size ) == 0 );
				TASK_CHECK( counters.inhibit_nonzero > 0 );
			}
			continue;
		}

		for ( ; tick < segment_end; tick++ )
		{
			if ( mode == drive_frame )
			{
				dsp.run( clocks_per_tick );
			}
			else
			{
				// Short blocks that still add up to exactly one DSP frame.
				dsp.run( 3 );
				dsp.run( 9 );
				dsp.run( 4 );
				dsp.run( 16 );
			}

			ref.tick();
			if ( check_tick( tick, pcm, ref, counters ) )
				return 1;

			// The whole 64 KiB image must match the reference after every tick:
			// this checks both the exact writeback address and that every other
			// byte is left alone.
			TASK_CHECK( memcmp( ram, ref.ram, ram_size ) == 0 );

			if ( tick >= 605 && tick < 695 )
				TASK_CHECK( memcmp( ram, inhibit_snapshot, ram_size ) == 0 );

			if ( tick == 575 || tick == 576 || tick == 695 || tick == 735 )
			{
				TASK_CHECK( read_s16( &ram [ref.last_addr & 0xFFFF] ) == ref.last_l );
				TASK_CHECK( read_s16( &ram [(ref.last_addr + 2) & 0xFFFF] ) == ref.last_r );
			}
		}
	}

	// The final RAM image includes every writeback of the sequence.
	TASK_CHECK( memcmp( ram, ref.ram, ram_size ) == 0 );
	TASK_CHECK( ref.offset == 0x0610 );
	TASK_CHECK( counters.inhibit_nonzero > 50 ); // inhibit never zeroed PCM
	TASK_CHECK( counters.mute_frames == 60 );
	TASK_CHECK( counters.mute_writes == 60 );     // mute never stopped writeback
	TASK_CHECK( counters.after_mute_nonzero > 0 );
	return 0;
}

int case_vector_shape()
{
	uint8_t ram [ram_size];
	uint8_t regs [Spc_Dsp::register_count];
	build_ram( ram );
	build_regs( regs );

	int sum_abs = 0;
	for ( int i = 0; i < 8; i++ )
		sum_abs += fir_coeff [i] < 0 ? -fir_coeff [i] : fir_coeff [i];
	TASK_CHECK( sum_abs <= 256 );

	TASK_CHECK( regs [Spc_Dsp::r_esa] == 0x20 );
	TASK_CHECK( regs [Spc_Dsp::r_edl] == 1 );

	int saw_pos_l = 0, saw_neg_l = 0, saw_pos_r = 0, saw_neg_r = 0, saw_diff = 0;
	for ( int frame = 0; frame < ram_size / 4; frame++ )
	{
		int l = read_s16( &ram [frame * 4 + 0] );
		int r = read_s16( &ram [frame * 4 + 2] );
		if ( l != r )
			saw_diff++;
		if ( l > 0 ) saw_pos_l++;
		if ( l < 0 ) saw_neg_l++;
		if ( r > 0 ) saw_pos_r++;
		if ( r < 0 ) saw_neg_r++;
	}
	TASK_CHECK( saw_diff == ram_size / 4 );
	TASK_CHECK( saw_pos_l && saw_neg_l && saw_pos_r && saw_neg_r );

	// The first EDL=1 ring contains both saturation extremes.
	int ring_l0 = read_s16( &ram [0x2000] );
	int ring_r0 = read_s16( &ram [0x2002] );
	int ring_l1 = read_s16( &ram [0x2004] );
	int ring_r1 = read_s16( &ram [0x2006] );
	TASK_CHECK( ring_l0 == 32767 && ring_r0 == -32768 );
	TASK_CHECK( ring_l1 == -32768 && ring_r1 == 32767 );
	TASK_CHECK( ring_l0 != ring_r0 && ring_l1 != ring_r1 );
	return 0;
}

int case_short_blocks()
{
	return run_echo_sequence( drive_subframe );
}

int case_whole_frames()
{
	return run_echo_sequence( drive_frame );
}

int case_whole_segments()
{
	return run_echo_sequence( drive_segment );
}

// Dedicated saturation scenario: a ring full of positive-left / negative-right
// extremes with a hot feedback register. The FIR accumulator and the feedback
// writeback both exceed 16 bits, so the reference and the DSP must agree on the
// exact clamping point and on the bytes written back.
int case_saturation_bounds()
{
	uint8_t initial_ram [ram_size];
	memset( initial_ram, 0, sizeof initial_ram );
	for ( int off = 0; off < 0x800; off += 4 )
	{
		write_s16( &initial_ram [0x2000 + off], 0x7FFF );
		write_s16( &initial_ram [0x2000 + off + 2], -0x8000 );
	}

	uint8_t regs [Spc_Dsp::register_count];
	build_regs( regs );
	regs [Spc_Dsp::r_efb]   = 0x7F;
	regs [Spc_Dsp::r_evoll] = 0x7F;
	regs [Spc_Dsp::r_evolr] = 0x7F;

	uint8_t ram [ram_size];
	memcpy( ram, initial_ram, sizeof ram );

	Spc_Dsp dsp;
	dsp.init( ram );
	dsp.load( regs );
	dsp.mute_voices( 0xFF );

	enum { ticks = 96 };
	short pcm [ticks * 2];
	memset( pcm, 0, sizeof pcm );
	dsp.set_output( pcm, ticks * 2 );

	EchoReference ref( initial_ram, regs );
	TickCounters counters = { 0, 0, 0, 0 };

	int saturated_ticks = 0;
	for ( int tick = 0; tick < ticks; tick++ )
	{
		dsp.run( clocks_per_tick );
		ref.tick();
		if ( check_tick( tick, pcm, ref, counters ) )
			return 1;
		TASK_CHECK( memcmp( ram, ref.ram, ram_size ) == 0 );

		if ( ref.last_l == 32767 && ref.last_r == -32768 )
		{
			saturated_ticks++;
			TASK_CHECK( read_s16( &ram [ref.last_addr] ) == 32767 );
			TASK_CHECK( read_s16( &ram [(ref.last_addr + 2) & 0xFFFF] ) == -32768 );
			TASK_CHECK( pcm [tick * 2 + 0] == 32767 );
			TASK_CHECK( pcm [tick * 2 + 1] == -32768 );
		}
	}
	TASK_CHECK( saturated_ticks > 0 );
	TASK_CHECK( ref.offset == (ticks * 4) % 0x800 );
	return 0;
}

} // namespace

const struct task_case task_cases [] = {
	{ "SpcEchoRing", "synthesised_vector_shape",            case_vector_shape    },
	{ "SpcEchoRing", "echo_sequence_short_blocks",          case_short_blocks    },
	{ "SpcEchoRing", "echo_sequence_whole_output_frames",   case_whole_frames    },
	{ "SpcEchoRing", "echo_sequence_whole_event_segments",  case_whole_segments  },
	{ "SpcEchoRing", "saturation_and_feedback_bounds",      case_saturation_bounds }
};
const size_t task_case_count = sizeof task_cases / sizeof task_cases [0];
