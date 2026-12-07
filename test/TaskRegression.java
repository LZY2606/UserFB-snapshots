import be.tarsos.dsp.*;
import be.tarsos.dsp.io.*;
import java.io.*;
import java.util.*;

/**
 * Regression checks for AudioDispatcher#setFrameRange and AudioEvent#getFrameSpan.
 * Covers: first window zero padding, half tail windows, windows that would only
 * contain overlap, short reading streams, continuing to read after the range,
 * empty ranges, incomplete PCM frames and the mutual exclusion with skip().
 */
public class TaskRegression {

	static final TarsosDSPAudioFormat FMT = new TarsosDSPAudioFormat(8000, 16, 1, true, false);

	/** Input stream that tracks the consumed bytes, limits read chunk sizes and notices close(). */
	static final class TrackedInput extends ByteArrayInputStream {
		boolean closed;
		long consumed;
		final int maxChunk;
		TrackedInput(byte[] bytes, int maxChunk) { super(bytes); this.maxChunk = maxChunk; }
		@Override public synchronized int read() {
			if (closed) throw new IllegalStateException("input was closed");
			int b = super.read();
			if (b != -1) consumed++;
			return b;
		}
		@Override public synchronized int read(byte[] b, int off, int len) {
			if (closed) throw new IllegalStateException("input was closed");
			int n = super.read(b, off, Math.min(len, maxChunk));
			if (n > 0) consumed += n;
			return n;
		}
		@Override public synchronized long skip(long n) {
			long s = super.skip(n);
			consumed += s;
			return s;
		}
		@Override public void close() { closed = true; }
	}

	/** Records what the dispatcher sends through the chain. */
	static final class Rec implements AudioProcessor {
		final List<FrameSpan> spans = new ArrayList<>();
		final List<float[]> buffers = new ArrayList<>();
		final List<Long> samplesProcessed = new ArrayList<>();
		int finishes;
		public boolean process(AudioEvent e) {
			spans.add(e.getFrameSpan());
			buffers.add(e.getFloatBuffer().clone());
			samplesProcessed.add(e.getSamplesProcessed());
			return true;
		}
		public void processingFinished() { finishes++; }
	}

	static void check(boolean cond, String msg) {
		if (!cond) throw new AssertionError(msg);
	}

	static void span(FrameSpan actual, long windowStart, long validFrom, long validTo, long newFrom, long newTo) {
		FrameSpan want = new FrameSpan(windowStart, validFrom, validTo, newFrom, newTo);
		check(want.equals(actual), "span mismatch: want " + want + " got " + actual);
	}

	/** 16 bit little endian mono PCM, frame i holds the value 1000 + i * 7. */
	static byte[] pcm(int frames) {
		byte[] b = new byte[frames * 2];
		for (int i = 0; i < frames; i++) {
			int v = 1000 + i * 7;
			b[2 * i] = (byte) (v & 0xFF);
			b[2 * i + 1] = (byte) ((v >> 8) & 0xFF);
		}
		return b;
	}

	static int sampleValue(int frame) { return 1000 + frame * 7; }

	static void expect(Class<? extends Throwable> type, Runnable r, String what) {
		try {
			r.run();
		} catch (Throwable t) {
			if (type.isInstance(t)) return;
			throw new AssertionError(what + ": expected " + type.getSimpleName() + " but got " + t);
		}
		throw new AssertionError(what + ": expected " + type.getSimpleName() + " but nothing was thrown");
	}

	static AudioDispatcher dispatcher(TrackedInput in, int buffer, int overlap, boolean padFirst, boolean padLast, long start, long end) {
		AudioDispatcher d = new AudioDispatcher(new UniversalAudioInputStream(in, FMT), buffer, overlap);
		d.setZeroPadFirstBuffer(padFirst);
		d.setZeroPadLastBuffer(padLast);
		d.setFrameRange(start, end);
		return d;
	}

	/** First window zero padding: the selection start is not aligned with the hop. */
	static void firstWindowZeroPad() {
		byte[] bytes = pcm(20);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 3, 9);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 3, "firstWindowZeroPad window count " + rec.spans.size());
		span(rec.spans.get(0), 1, 3, 5, 3, 5);
		span(rec.spans.get(1), 3, 3, 7, 5, 7);
		span(rec.spans.get(2), 5, 5, 9, 7, 9);
		// zero padding before the selection start is not real input
		check(rec.buffers.get(0)[0] == 0f && rec.buffers.get(0)[1] == 0f, "first window not zero padded");
		check(rec.buffers.get(0)[2] != 0f && rec.buffers.get(0)[3] != 0f, "first window misses real samples");
		// overlap is carried over, not read again
		check(rec.buffers.get(1)[0] == rec.buffers.get(0)[2] && rec.buffers.get(1)[1] == rec.buffers.get(0)[3], "overlap mismatch");
		// absolute clock: samples processed before each window's new data
		check(rec.samplesProcessed.get(0) == 3 && rec.samplesProcessed.get(1) == 5 && rec.samplesProcessed.get(2) == 7,
				"absolute clock off: " + rec.samplesProcessed);
		check(rec.finishes == 1, "finishes " + rec.finishes);
		check(!in.closed, "stream must stay open in frame range mode");
	}

	/** Half tail window: the selection ends in the middle of a window. */
	static void halfTailWindow() {
		byte[] bytes = pcm(20);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 3, 8);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 3, "halfTailWindow window count " + rec.spans.size());
		span(rec.spans.get(2), 5, 5, 8, 7, 8);
		float[] tail = rec.buffers.get(2);
		check(tail.length == 4, "tail window shape " + tail.length);
		check(tail[0] == rec.buffers.get(1)[2] && tail[1] == rec.buffers.get(1)[3], "tail overlap mismatch");
		check(tail[2] != 0f, "tail misses its single new sample");
		check(tail[3] == 0f, "zero padding after the selection end");
		check(rec.finishes == 1 && !in.closed, "halfTailWindow finish/close");
	}

	/** Only overlap left, no new samples: no extra window may be dispatched. */
	static void overlapOnlyWindowNotDispatched() {
		// (a) the selection ends exactly on a window boundary
		byte[] bytes = pcm(20);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 3, 7);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 2, "boundary end must not add an overlap-only window: " + rec.spans);
		span(rec.spans.get(0), 1, 3, 5, 3, 5);
		span(rec.spans.get(1), 3, 3, 7, 5, 7);
		check(rec.finishes == 1 && !in.closed, "overlapOnly (a) finish/close");

		// (b) early EOF exactly on a window boundary: end at the actual frames
		byte[] shortBytes = pcm(7);
		TrackedInput shortIn = new TrackedInput(shortBytes, Integer.MAX_VALUE);
		AudioDispatcher d2 = dispatcher(shortIn, 4, 2, true, true, 3, 100);
		Rec rec2 = new Rec();
		d2.addAudioProcessor(rec2);
		d2.run();
		check(rec2.spans.size() == 2, "early EOF must not add an overlap-only window: " + rec2.spans);
		span(rec2.spans.get(1), 3, 3, 7, 5, 7);
		check(rec2.finishes == 1 && !shortIn.closed, "overlapOnly (b) finish/close");
	}

	/** Short reads: a stream that only returns a few bytes per read call. */
	static void shortReadStream() {
		byte[] bytes = pcm(20);
		TrackedInput in = new TrackedInput(bytes, 3); // 3 bytes per read at most
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 3, 8);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 3, "shortRead window count " + rec.spans.size());
		span(rec.spans.get(0), 1, 3, 5, 3, 5);
		span(rec.spans.get(1), 3, 3, 7, 5, 7);
		span(rec.spans.get(2), 5, 5, 8, 7, 8);
		// padding, overlap and the absolute clock stay consistent under short tail reads
		check(rec.buffers.get(0)[0] == 0f && rec.buffers.get(0)[1] == 0f, "shortRead first window padding");
		check(rec.buffers.get(2)[0] == rec.buffers.get(1)[2], "shortRead overlap");
		check(rec.buffers.get(2)[3] == 0f, "shortRead tail padding");
		check(rec.samplesProcessed.get(0) == 3 && rec.samplesProcessed.get(1) == 5 && rec.samplesProcessed.get(2) == 7,
				"shortRead absolute clock off: " + rec.samplesProcessed);
		check(rec.finishes == 1 && !in.closed, "shortRead finish/close");
	}

	/** After the range the caller keeps reading the PCM that follows the cut. */
	static void continueReadingAfterRange() {
		byte[] bytes = pcm(16);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 4, 10);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 3, "continueReading window count " + rec.spans.size());
		span(rec.spans.get(0), 2, 4, 6, 4, 6);
		span(rec.spans.get(2), 6, 6, 10, 8, 10);
		// exactly the frames of the range were consumed, nothing before or after
		check(in.consumed == 10 * 2, "consumed " + in.consumed + " expected 20");
		check(!in.closed, "stream closed by dispatcher");
		int lo = in.read();
		int hi = in.read();
		check(lo == (sampleValue(10) & 0xFF) && hi == ((sampleValue(10) >> 8) & 0xFF),
				"first frame after the range is not frame 10");
		in.close(); // the caller closes
		check(rec.finishes == 1, "continueReading finishes " + rec.finishes);
	}

	/** An empty range dispatches nothing but still finishes exactly once. */
	static void emptyRange() {
		byte[] bytes = pcm(16);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 4, 4);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.isEmpty(), "empty range dispatched windows");
		check(rec.finishes == 1, "emptyRange finishes " + rec.finishes);
		check(!in.closed && in.consumed == 4 * 2, "emptyRange stream state");
		check(in.read() == (sampleValue(4) & 0xFF), "emptyRange positioned at frame 4");
	}

	/** A block that does not hold a whole number of PCM frames is an input error. */
	static void incompletePcmFrameIsInputError() {
		byte[] bytes = pcm(20);
		byte[] odd = Arrays.copyOf(bytes, 9); // 4.5 frames
		TrackedInput in = new TrackedInput(odd, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, true, true, 0, 100);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		final boolean[] failed = { false };
		try {
			d.run();
		} catch (Error e) {
			failed[0] = e.getMessage() != null && e.getMessage().contains("PCM frames");
		}
		check(failed[0], "incomplete PCM frame did not raise an input error");
		check(rec.spans.size() == 2, "windows before the broken block: " + rec.spans.size());
	}

	/** setFrameRange is mutually exclusive with skip() and only allowed before run(). */
	static void configurationRules() {
		byte[] bytes = pcm(16);

		AudioDispatcher afterSkip = new AudioDispatcher(new UniversalAudioInputStream(new TrackedInput(bytes, Integer.MAX_VALUE), FMT), 4, 2);
		afterSkip.skip(0.5);
		expect(IllegalStateException.class, () -> afterSkip.setFrameRange(1, 2), "setFrameRange after skip");

		AudioDispatcher afterRange = new AudioDispatcher(new UniversalAudioInputStream(new TrackedInput(bytes, Integer.MAX_VALUE), FMT), 4, 2);
		afterRange.setFrameRange(0, 4);
		expect(IllegalStateException.class, () -> afterRange.skip(0.5), "skip after setFrameRange");

		AudioDispatcher invalid = new AudioDispatcher(new UniversalAudioInputStream(new TrackedInput(bytes, Integer.MAX_VALUE), FMT), 4, 2);
		expect(IllegalArgumentException.class, () -> invalid.setFrameRange(5, 3), "end before start");
		expect(IllegalArgumentException.class, () -> invalid.setFrameRange(-1, 3), "negative start");

		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher late = dispatcher(in, 4, 2, true, true, 2, 6);
		late.addAudioProcessor(new Rec());
		late.run();
		expect(IllegalStateException.class, () -> late.setFrameRange(0, 2), "setFrameRange after run");
	}

	/** Without a range the original closing and overlap rules apply and getFrameSpan() is null. */
	static void noRangeKeepsOriginalBehavior() {
		byte[] bytes = pcm(10);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = new AudioDispatcher(new UniversalAudioInputStream(in, FMT), 4, 2);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 4, "noRange window count " + rec.spans.size());
		check(rec.spans.stream().allMatch(Objects::isNull), "getFrameSpan() must be null without a range");
		check(in.closed, "without a range the dispatcher closes the stream");
	}

	/** The zero pad switches keep determining the shape of the first and last buffer. */
	static void zeroPadSwitchesShapeBuffers() {
		// no first buffer padding: the first window starts at the selection start
		byte[] bytes = pcm(20);
		TrackedInput in = new TrackedInput(bytes, Integer.MAX_VALUE);
		AudioDispatcher d = dispatcher(in, 4, 2, false, true, 2, 8);
		Rec rec = new Rec();
		d.addAudioProcessor(rec);
		d.run();
		check(rec.spans.size() == 2, "noPadFirst window count " + rec.spans.size());
		span(rec.spans.get(0), 2, 2, 6, 2, 6);
		span(rec.spans.get(1), 4, 4, 8, 6, 8);

		// no last buffer padding: the tail window is shortened instead of zero padded
		TrackedInput in2 = new TrackedInput(pcm(20), Integer.MAX_VALUE);
		AudioDispatcher d2 = dispatcher(in2, 4, 2, true, false, 3, 8);
		Rec rec2 = new Rec();
		d2.addAudioProcessor(rec2);
		d2.run();
		check(rec2.spans.size() == 3, "noPadLast window count " + rec2.spans.size());
		span(rec2.spans.get(2), 5, 5, 8, 7, 8);
		check(rec2.buffers.get(2).length == 3, "shortened tail buffer length " + rec2.buffers.get(2).length);
		check(rec2.finishes == 1 && !in2.closed, "noPadLast finish/close");
	}

	public static void main(String[] args) {
		firstWindowZeroPad();
		halfTailWindow();
		overlapOnlyWindowNotDispatched();
		shortReadStream();
		continueReadingAfterRange();
		emptyRange();
		incompletePcmFrameIsInputError();
		configurationRules();
		noRangeKeepsOriginalBehavior();
		zeroPadSwitchesShapeBuffers();
		System.out.println("CLIP_WINDOWS_COMPLETE");
	}
}
