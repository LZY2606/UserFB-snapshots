import be.tarsos.dsp.*;
import be.tarsos.dsp.io.*;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Regression checks for explicit frame range processing in {@link AudioDispatcher}.
 *
 * Run with: bash task_support/run.sh target (JDK 17+).
 */
public class TaskRegression {

	/* ------------------------------------------------------------------ */
	/* Test doubles                                                       */
	/* ------------------------------------------------------------------ */

	/** An input that returns at most a few bytes per read and can be closed. */
	static final class ShortReadInput extends ByteArrayInputStream {
		final int maxChunk;
		boolean closed;
		long bytesConsumed;

		ShortReadInput(byte[] bytes, int maxChunk) {
			super(bytes);
			this.maxChunk = maxChunk;
		}

		@Override
		public synchronized int read() {
			ensureOpen();
			int value = super.read();
			if(value >= 0){
				bytesConsumed++;
			}
			return value;
		}

		@Override
		public synchronized int read(byte[] b, int off, int len) {
			ensureOpen();
			int n = super.read(b, off, Math.min(len, maxChunk));
			if(n > 0){
				bytesConsumed += n;
			}
			return n;
		}

		@Override
		public synchronized long skip(long n) {
			ensureOpen();
			long skipped = super.skip(n);
			bytesConsumed += skipped;
			return skipped;
		}

		@Override
		public void close() {
			closed = true;
		}

		private void ensureOpen() {
			if(closed){
				throw new IllegalStateException("input was closed by the dispatcher");
			}
		}
	}

	/** Captures the frame spans and buffers that flow through the chain. */
	static final class Capture implements AudioProcessor {
		final List<FrameSpan> spans = new ArrayList<>();
		final List<float[]> buffers = new ArrayList<>();
		final List<Integer> overlaps = new ArrayList<>();
		final List<Double> timestamps = new ArrayList<>();
		int finished;

		@Override
		public boolean process(AudioEvent event) {
			spans.add(event.getFrameSpan());
			buffers.add(event.getFloatBuffer().clone());
			overlaps.add(event.getOverlap());
			timestamps.add(event.getTimeStamp());
			return true;
		}

		@Override
		public void processingFinished() {
			finished++;
		}
	}

	/* ------------------------------------------------------------------ */
	/* Helpers                                                            */
	/* ------------------------------------------------------------------ */

	static final float TOLERANCE = 1.0f / 32767.0f + 1.0e-6f;

	static byte[] rampBytes(int frames) {
		byte[] bytes = new byte[frames * 2];
		for (int i = 0; i < frames; i++) {
			int value = 100 + i;
			bytes[2 * i] = (byte) value;
			bytes[2 * i + 1] = (byte) (value >>> 8);
		}
		return bytes;
	}

	static float sampleFor(int frame) {
		return (100 + frame) / 32767.0f;
	}

	static void assertTrue(boolean condition, String message) {
		if (!condition) {
			throw new AssertionError(message);
		}
	}

	static void assertEq(long expected, long actual, String message) {
		if (expected != actual) {
			throw new AssertionError(message + " expected=" + expected + " actual=" + actual);
		}
	}

	static void assertSample(float expected, float actual, String message) {
		if (Math.abs(expected - actual) > TOLERANCE) {
			throw new AssertionError(message + " expected=" + expected + " actual=" + actual);
		}
	}

	static AudioDispatcher dispatcher(ShortReadInput input, int bufferSize, int overlap) {
		TarsosDSPAudioFormat format = new TarsosDSPAudioFormat(8000, 16, 1, true, false);
		return new AudioDispatcher(new UniversalAudioInputStream(input, format), bufferSize, overlap);
	}

	static void assertSpan(FrameSpan expected, FrameSpan actual) {
		if (!expected.equals(actual)) {
			throw new AssertionError("span expected=" + expected + " actual=" + actual);
		}
	}

	/** Run a dispatcher to completion and return what it produced. */
	static Capture run(AudioDispatcher dispatcher) {
		Capture capture = new Capture();
		dispatcher.addAudioProcessor(capture);
		dispatcher.run();
		return capture;
	}

	/* ------------------------------------------------------------------ */
	/* Cases                                                              */
	/* ------------------------------------------------------------------ */

	/**
	 * First window zero padded: the array starts 'overlap' frames before the
	 * selection, the real input starts at array position 'overlap', and
	 * windowStart reports the (earlier) absolute array start.
	 */
	static void firstWindowZeroPadded() {
		ShortReadInput input = new ShortReadInput(rampBytes(26), 3);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(true);
		d.setZeroPadLastBuffer(true);
		d.setFrameRange(3, 8);
		Capture c = run(d);

		assertEq(3, c.spans.size(), "window count");
		assertSpan(new FrameSpan(1, 3, 5, 3, 5), c.spans.get(0));
		assertSpan(new FrameSpan(3, 3, 7, 5, 7), c.spans.get(1));
		assertSpan(new FrameSpan(5, 5, 8, 7, 8), c.spans.get(2));

		// The padded positions are zeros and must not be claimed as input.
		float[] first = c.buffers.get(0);
		assertEq(4, first.length, "padded array keeps its shape");
		assertSample(0f, first[0], "first padded sample");
		assertSample(0f, first[1], "second padded sample");
		assertSample(sampleFor(3), first[2], "first real sample");
		assertSample(sampleFor(4), first[3], "second real sample");

		// Overlap is carried, but not re-reported as new content.
		float[] second = c.buffers.get(1);
		assertSample(sampleFor(3), second[0], "overlap from previous window");
		assertSample(sampleFor(4), second[1], "overlap from previous window");
		assertSample(sampleFor(5), second[2], "new sample");
		assertSample(sampleFor(6), second[3], "new sample");
		assertEq(2, c.overlaps.get(0), "first window overlap");
		assertEq(2, c.overlaps.get(1), "second window overlap");

		// The trailing window is padded with zeros, not with invented input.
		float[] third = c.buffers.get(2);
		assertSample(sampleFor(5), third[0], "overlap");
		assertSample(sampleFor(6), third[1], "overlap");
		assertSample(sampleFor(7), third[2], "last real sample");
		assertSample(0f, third[3], "trailing zero padding");
		assertTrue(c.spans.get(2).validTo() == 8 && c.spans.get(2).newTo() == 8,
				"trailing window valid/new bounds");

		assertEq(1, c.finished, "finished exactly once");
		assertTrue(!input.closed, "explicit range must not close the caller's input");
	}

	/**
	 * A selection whose tail is only half a window: with zeroPadLastBuffer the
	 * array keeps its size, validTo stops at the selection end and the rest is
	 * zero. The short read must not shift or duplicate samples.
	 */
	static void halfTailWindowZeroPadded() {
		ShortReadInput input = new ShortReadInput(rampBytes(20), 1);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(false);
		d.setZeroPadLastBuffer(true);
		d.setFrameRange(2, 9);
		Capture c = run(d);

		assertEq(3, c.spans.size(), "window count");
		assertSpan(new FrameSpan(2, 2, 6, 2, 6), c.spans.get(0));
		assertSpan(new FrameSpan(4, 4, 8, 6, 8), c.spans.get(1));
		assertSpan(new FrameSpan(6, 6, 9, 8, 9), c.spans.get(2));

		float[] tail = c.buffers.get(2);
		assertEq(4, tail.length, "zero padded tail keeps the array size");
		assertSample(sampleFor(6), tail[0], "tail overlap 0");
		assertSample(sampleFor(7), tail[1], "tail overlap 1");
		assertSample(sampleFor(8), tail[2], "tail real sample");
		assertSample(0f, tail[3], "tail zero padding");
	}

	/**
	 * The same half tail without last-buffer padding: the array is shortened
	 * to the real input only.
	 */
	static void halfTailWindowUnpadded() {
		ShortReadInput input = new ShortReadInput(rampBytes(20), 1);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(false);
		d.setZeroPadLastBuffer(false);
		d.setFrameRange(2, 9);
		Capture c = run(d);

		assertEq(3, c.spans.size(), "window count");
		assertSpan(new FrameSpan(2, 2, 6, 2, 6), c.spans.get(0));
		assertSpan(new FrameSpan(4, 4, 8, 6, 8), c.spans.get(1));
		assertSpan(new FrameSpan(6, 6, 9, 8, 9), c.spans.get(2));

		float[] tail = c.buffers.get(2);
		assertEq(3, tail.length, "unpadded tail is shortened to the real input");
		assertSample(sampleFor(6), tail[0], "tail overlap 0");
		assertSample(sampleFor(7), tail[1], "tail overlap 1");
		assertSample(sampleFor(8), tail[2], "tail real sample");
	}

	/**
	 * A range that ends exactly on a window boundary with overlap: the next
	 * would-be window only repeats overlap and must not be dispatched.
	 */
	static void overlapOnlyTailNotDispatched() {
		ShortReadInput input = new ShortReadInput(rampBytes(20), 2);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(false);
		d.setZeroPadLastBuffer(true);
		// step = 2, windows [0,4), [2,6), [4,8); range [0,6) must stop after
		// [4,6) because [6,8) would contain no new frame.
		d.setFrameRange(0, 6);
		Capture c = run(d);

		assertEq(2, c.spans.size(), "only windows with new samples are dispatched");
		assertSpan(new FrameSpan(0, 0, 4, 0, 4), c.spans.get(0));
		assertSpan(new FrameSpan(2, 2, 6, 4, 6), c.spans.get(1));
		assertEq(1, c.finished, "finished exactly once");
	}

	/**
	 * The input runs out before the selection: process what exists, stop at the
	 * real end, and report consistent absolute bounds.
	 */
	static void shortInputEndsBeforeRange() {
		ShortReadInput input = new ShortReadInput(rampBytes(6), 1);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(false);
		d.setZeroPadLastBuffer(true);
		d.setFrameRange(1, 100);
		Capture c = run(d);

		assertEq(2, c.spans.size(), "windows for the available frames only");
		assertSpan(new FrameSpan(1, 1, 5, 1, 5), c.spans.get(0));
		assertSpan(new FrameSpan(3, 3, 6, 5, 6), c.spans.get(1));
		assertEq(6, c.spans.get(c.spans.size() - 1).validTo(), "ends at the real end");

		float[] tail = c.buffers.get(1);
		assertEq(4, tail.length, "zero pad keeps the shape");
		assertSample(sampleFor(3), tail[0], "overlap 0");
		assertSample(sampleFor(4), tail[1], "overlap 1");
		assertSample(sampleFor(5), tail[2], "last real sample");
		assertSample(0f, tail[3], "padding after the real end");
		assertTrue(!input.closed, "input stays open");
	}

	/**
	 * After processing the selection the caller can continue reading the PCM
	 * that follows the clip, from the same stream, and close it themselves.
	 */
	static void callerReadsAfterSelection() throws IOException {
		ShortReadInput input = new ShortReadInput(rampBytes(26), 3);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(true);
		d.setZeroPadLastBuffer(true);
		d.setFrameRange(3, 8);
		run(d);

		assertTrue(!input.closed, "input stays open for the caller");

		// The next byte is the first byte of frame 8.
		byte[] next = new byte[4];
		int read = 0;
		while (read < next.length) {
			int n = input.read(next, read, next.length - read);
			if (n < 0) {
				break;
			}
			read += n;
		}
		assertEq(4, read, "caller can read past the selection");
		int frame8 = (next[0] & 0xFF) | ((next[1] & 0xFF) << 8);
		int frame9 = (next[2] & 0xFF) | ((next[3] & 0xFF) << 8);
		assertEq(108, frame8, "first frame after the selection");
		assertEq(109, frame9, "second frame after the selection");
		input.close();
		assertTrue(input.closed, "caller closes the input");
	}

	/**
	 * An empty selection touches nothing, calls no processor and notifies once.
	 */
	static void emptyRange() {
		ShortReadInput input = new ShortReadInput(rampBytes(10), 1);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setFrameRange(2, 2);
		Capture c = run(d);
		assertEq(0, c.spans.size(), "no windows for an empty selection");
		assertEq(1, c.finished, "finished once for an empty selection");
		assertEq(0, input.bytesConsumed, "empty selection reads nothing");
		assertTrue(!input.closed, "input stays open");
	}

	/**
	 * The saved FrameSpan instances are immutable snapshots: later windows do
	 * not mutate them.
	 */
	static void spansAreSnapshots() {
		ShortReadInput input = new ShortReadInput(rampBytes(20), 2);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(false);
		d.setZeroPadLastBuffer(true);
		d.setFrameRange(0, 10);
		Capture c = run(d);

		FrameSpan first = c.spans.get(0);
		FrameSpan second = c.spans.get(1);
		assertTrue(first != second, "distinct spans per window");
		assertSpan(new FrameSpan(0, 0, 4, 0, 4), first);
		assertEq(0, first.windowStart(), "first span still reports its own start");
	}

	/**
	 * Without setFrameRange the legacy behaviour is unchanged and getFrameSpan()
	 * is null.
	 */
	static void legacyModeUnchanged() {
		ShortReadInput input = new ShortReadInput(rampBytes(10), 4);
		AudioDispatcher d = dispatcher(input, 4, 2);
		Capture c = run(d);

		assertEq(4, c.spans.size(), "legacy window count");
		for (FrameSpan span : c.spans) {
			assertTrue(span == null, "no frame span in legacy mode");
		}
		assertEq(4, c.buffers.get(1).length, "legacy buffers keep their size");
		assertEq(2, c.overlaps.get(1), "legacy overlap unchanged");
		assertEq(1, c.finished, "legacy finished once");
		assertTrue(input.closed, "legacy mode closes the input as before");
	}

	/** setFrameRange may not be combined with skip(seconds). */
	static void skipAndRangeAreExclusive() {
		ShortReadInput input = new ShortReadInput(rampBytes(10), 1);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setFrameRange(0, 4);
		boolean threw = false;
		try {
			d.skip(1.0);
		} catch (IllegalStateException expected) {
			threw = true;
		}
		assertTrue(threw, "skip after setFrameRange must fail");

		AudioDispatcher other = dispatcher(new ShortReadInput(rampBytes(10), 1), 4, 2);
		other.skip(0.0001);
		threw = false;
		try {
			other.setFrameRange(0, 4);
		} catch (IllegalStateException expected) {
			threw = true;
		}
		assertTrue(threw, "setFrameRange after skip must fail");
	}

	/** setFrameRange may not be called after run(). */
	static void rangeAfterRunRejected() {
		ShortReadInput input = new ShortReadInput(rampBytes(10), 1);
		AudioDispatcher d = dispatcher(input, 4, 2);
		run(d);
		boolean threw = false;
		try {
			d.setFrameRange(0, 4);
		} catch (IllegalStateException expected) {
			threw = true;
		}
		assertTrue(threw, "setFrameRange after run must fail");
	}

	/**
	 * Absolute timestamps across a first window that starts before the
	 * selection.
	 */
	static void absoluteTimestamps() {
		ShortReadInput input = new ShortReadInput(rampBytes(20), 2);
		AudioDispatcher d = dispatcher(input, 4, 2);
		d.setZeroPadFirstBuffer(true);
		d.setZeroPadLastBuffer(true);
		d.setFrameRange(3, 9);
		Capture c = run(d);

		double sampleRate = 8000.0;
		for (int i = 0; i < c.spans.size(); i++) {
			FrameSpan span = c.spans.get(i);
			double expected = span.windowStart() / sampleRate;
			assertTrue(Math.abs(c.timestamps.get(i) - expected) < 1.0e-9,
					"timestamp window " + i + " expected=" + expected + " actual=" + c.timestamps.get(i));
		}
		assertEq(1, c.spans.get(0).windowStart(), "first window starts before the selection");
	}

	/* ------------------------------------------------------------------ */
	/* Main                                                               */
	/* ------------------------------------------------------------------ */

	public static void main(String[] args) throws Exception {
		firstWindowZeroPadded();
		halfTailWindowZeroPadded();
		halfTailWindowUnpadded();
		overlapOnlyTailNotDispatched();
		shortInputEndsBeforeRange();
		callerReadsAfterSelection();
		emptyRange();
		spansAreSnapshots();
		legacyModeUnchanged();
		skipAndRangeAreExclusive();
		rangeAfterRunRejected();
		absoluteTimestamps();

		System.out.println("first_window_padded=1 half_tail_padded=1 half_tail_unpadded=1");
		System.out.println("overlap_only_tail=1 short_input=1 caller_continues=1 empty=1");
		System.out.println("spans_immutable=1 legacy_mode=1 exclusivity=1 timestamps=1");
		System.out.println("CLIP_WINDOWS_COMPLETE");
	}
}
