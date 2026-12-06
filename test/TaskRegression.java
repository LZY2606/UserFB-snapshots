import be.tarsos.dsp.*;
import be.tarsos.dsp.io.*;
import java.io.*;
import java.util.*;

/**
 * Runnable regression checks for explicit absolute frame ranges.
 * Run with: bash task_support/run.sh target
 */
public class TaskRegression {

  static final TarsosDSPAudioFormat FORMAT =
      new TarsosDSPAudioFormat(8000, 16, 1, true, false);

  /** 16-bit signed little-endian mono input with a bounded number of bytes per read. */
  static class LimitedInput extends ByteArrayInputStream {
    boolean closed;
    final int maxBytesPerRead;
    int readCalls;

    LimitedInput(byte[] bytes, int maxBytesPerRead) {
      super(bytes);
      this.maxBytesPerRead = maxBytesPerRead;
    }

    @Override
    public synchronized int read() {
      if (closed) throw new IllegalStateException("input was closed");
      return super.read();
    }

    @Override
    public synchronized int read(byte[] b, int off, int len) {
      if (closed) throw new IllegalStateException("input was closed");
      readCalls++;
      return super.read(b, off, Math.min(len, maxBytesPerRead));
    }

    @Override
    public void close() {
      closed = true;
    }
  }

  /** Keeps every window, even though the dispatcher reuses its arrays. */
  static class Recorder implements AudioProcessor {
    final List<FrameSpan> spans = new ArrayList<>();
    final List<float[]> samples = new ArrayList<>();
    final List<Integer> overlaps = new ArrayList<>();
    final List<Double> timestamps = new ArrayList<>();
    int finished;

    @Override
    public boolean process(AudioEvent event) {
      spans.add(event.getFrameSpan());
      samples.add(event.getFloatBuffer().clone());
      overlaps.add(event.getOverlap());
      timestamps.add(event.getTimeStamp());
      return true;
    }

    @Override
    public void processingFinished() {
      finished++;
    }
  }

  static byte[] pcm(int frames) {
    byte[] bytes = new byte[frames * 2];
    for (int i = 0; i < frames; i++) {
      // Distinct, non-zero samples so a real frame can never be mistaken for padding.
      // The byte layout must match the little-endian 16-bit converter.
      int value = 1000 + i;
      bytes[2 * i] = (byte) value;
      bytes[2 * i + 1] = (byte) (value >> 8);
    }
    return bytes;
  }

  static AudioDispatcher dispatcher(TarsosDSPAudioInputStream stream, Recorder recorder) {
    AudioDispatcher dispatcher = new AudioDispatcher(stream, 4, 2);
    dispatcher.addAudioProcessor(recorder);
    return dispatcher;
  }

  static void check(boolean condition, String message) {
    if (!condition) throw new AssertionError(message);
  }

  static void checkSpan(FrameSpan actual, long windowStart, long validFrom, long validTo,
                        long newFrom, long newTo, String label) {
    FrameSpan expected = new FrameSpan(windowStart, validFrom, validTo, newFrom, newTo);
    check(expected.equals(actual), label + ": expected " + expected + " but was " + actual);
    // Also exercise record accessors rather than only equals().
    check(actual.windowStart() == windowStart, label + ": windowStart");
    check(actual.validFrom() == validFrom, label + ": validFrom");
    check(actual.validTo() == validTo, label + ": validTo");
    check(actual.newFrom() == newFrom, label + ": newFrom");
    check(actual.newTo() == newTo, label + ": newTo");
  }

  /** Converts an 16-bit signed little-endian pool frame back to a comparable value. */
  static int poolValue(int frame) {
    return 1000 + frame;
  }

  /** The converter outputs signed samples scaled by 1/32767. */
  static void checkSample(float actual, int frame, String label) {
    float expected = poolValue(frame) * (1.0f / 32767.0f);
    check(Math.abs(actual - expected) < 1e-4f,
        label + ": expected frame " + frame + " (" + expected + ") but was " + actual);
  }

  /** The first window is zero padded at the front and the selection ends inside a step. */
  static void firstWindowPadding() {
    byte[] bytes = pcm(13);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 3);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setZeroPadFirstBuffer(true);
    dispatcher.setFrameRange(3, 8);
    dispatcher.run();

    check(recorder.spans.size() == 3, "first pad windows: " + recorder.spans.size());
    checkSpan(recorder.spans.get(0), 1, 3, 5, 3, 5, "first pad window 0");
    checkSpan(recorder.spans.get(1), 3, 3, 7, 5, 7, "first pad window 1");
    checkSpan(recorder.spans.get(2), 5, 5, 8, 7, 8, "first pad window 2");
    check(recorder.overlaps.get(0) == 2 && recorder.overlaps.get(1) == 2, "overlaps");
    check(Math.abs(recorder.timestamps.get(0) - 1 / 8000.0) < 1e-9, "absolute timestamp window 0");
    check(Math.abs(recorder.timestamps.get(1) - 3 / 8000.0) < 1e-9, "absolute timestamp window 1");
    check(Math.abs(recorder.timestamps.get(2) - 5 / 8000.0) < 1e-9, "absolute timestamp window 2");

    float[] first = recorder.samples.get(0);
    float[] second = recorder.samples.get(1);
    float[] third = recorder.samples.get(2);
    check(first.length == 4, "first array keeps its size");
    check(first[0] == 0f && first[1] == 0f, "first array leading padding");
    check(second[0] == first[2] && second[1] == first[3], "overlap values carried over");
    check(third[0] == second[2] && third[1] == second[3], "second overlap carried over");
    check(third[3] == 0f, "only the unused tail slot is padding");
    // Each real slot maps to the right absolute source frame.
    checkSample(first[2], 3, "window 0 frame 3");
    checkSample(first[3], 4, "window 0 frame 4");
    checkSample(second[1], 5, "window 1 frame 5");
    checkSample(second[2], 7, "window 1 frame 7");
    checkSample(third[2], 8, "window 2 frame 8");
    // A stored span must not have been touched by the later windows.
    checkSpan(recorder.spans.get(0), 1, 3, 5, 3, 5, "saved first span");
    check(recorder.finished == 1, "processingFinished once");
    check(!input.closed, "explicit frame range must not close caller input");
  }

  /** The selection tail is only half a window: the real tail must be identifiable after padding. */
  static void halfTail() {
    byte[] bytes = pcm(10);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 2);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setZeroPadFirstBuffer(false);
    dispatcher.setZeroPadLastBuffer(true);
    dispatcher.setFrameRange(2, 7);
    dispatcher.run();

    check(recorder.spans.size() == 2, "half tail windows: " + recorder.spans.size());
    checkSpan(recorder.spans.get(0), 2, 2, 6, 2, 6, "half tail window 0");
    checkSpan(recorder.spans.get(1), 4, 4, 7, 6, 7, "half tail window 1");
    check(recorder.samples.get(0).length == 4, "full first array");
    check(recorder.samples.get(1).length == 4,
        "padded tail keeps array size");
    check(recorder.samples.get(1)[3] == 0f,
        "padded tail slot is zero after validTo");
    check(recorder.samples.get(1)[0] == recorder.samples.get(0)[2], "last window starts with overlap");
    checkSample(recorder.samples.get(1)[1], 6, "half tail window frame 6");
    check(Math.abs(recorder.timestamps.get(1) - 4 / 8000.0) < 1e-9, "tail timestamp is absolute");
    check(recorder.finished == 1 && !input.closed, "finish once, input open");
  }

  /**
   * The next window would consist only of the previous overlap (no new samples).
   * It must not be dispatched as if it contained new content.
   */
  static void overlapOnlyTail() {
    byte[] bytes = pcm(10);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 2);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setZeroPadFirstBuffer(true);
    dispatcher.setFrameRange(2, 6);
    dispatcher.run();

    // Windows cover [0,4) then [2,6). The would-be [4,8) has nothing new and is dropped.
    check(recorder.spans.size() == 2, "overlap-only windows: " + recorder.spans.size());
    checkSpan(recorder.spans.get(0), 0, 2, 4, 2, 4, "overlap-only window 0");
    checkSpan(recorder.spans.get(1), 2, 2, 6, 4, 6, "overlap-only window 1");
    checkSample(recorder.samples.get(1)[0], 4, "overlap sample is frame 4");
    checkSample(recorder.samples.get(1)[1], 5, "last new sample is frame 5");
    // Every dispatched window introduced new samples; none is pure overlap.
    for (FrameSpan span : recorder.spans) {
      check(span.newTo() > span.newFrom(), "window must contain new samples: " + span);
    }
    check(recorder.finished == 1 && !input.closed, "finish once, input open");
  }

  /** Short reads: the reader asks for small chunks, but frames must still be assembled exactly. */
  static void shortReads() {
    byte[] bytes = pcm(20);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 3);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setZeroPadFirstBuffer(false);
    dispatcher.setZeroPadLastBuffer(false);
    dispatcher.setFrameRange(5, 14);
    dispatcher.run();

    check(recorder.spans.size() == 4, "short read windows: " + recorder.spans.size());
    checkSpan(recorder.spans.get(0), 5, 5, 9, 5, 9, "short read window 0");
    checkSpan(recorder.spans.get(1), 7, 7, 11, 9, 11, "short read window 1");
    checkSpan(recorder.spans.get(2), 9, 9, 13, 11, 13, "short read window 2");
    checkSpan(recorder.spans.get(3), 11, 11, 14, 13, 14, "short read window 3");
    check(recorder.samples.get(3).length == 2 + 1, "short final array keeps overlap + new samples");
    checkSample(recorder.samples.get(3)[2], 13, "short final window last frame 13");
    check(recorder.samples.get(0).length == 4 && recorder.samples.get(1).length == 4,
        "full windows keep their size");
    check(recorder.finished == 1, "processingFinished once");
  }

  /** Early EOF: the selection promises more than the input has; stop at the real last frame. */
  static void earlyEof() {
    byte[] bytes = pcm(10);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 2);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setZeroPadFirstBuffer(false);
    dispatcher.setZeroPadLastBuffer(true);
    dispatcher.setFrameRange(3, 14);
    dispatcher.run();

    // First window is [3,7); later windows ask for two frames each. The last
    // requests frames 9..10 but only frame 9 exists.
    check(recorder.spans.size() == 3, "early EOF windows: " + recorder.spans.size());
    checkSpan(recorder.spans.get(0), 3, 3, 7, 3, 7, "early EOF window 0");
    checkSpan(recorder.spans.get(1), 5, 5, 9, 7, 9, "early EOF window 1");
    checkSpan(recorder.spans.get(2), 7, 7, 10, 9, 10, "early EOF window 2");
    float[] last = recorder.samples.get(2);
    check(last.length == 4, "last array keeps its size");
    checkSample(last[2], 9, "last real sample is frame 9");
    check(last[3] == 0f, "early EOF tail padded, not invented");
    check(recorder.finished == 1 && !input.closed, "finish once, input open");
  }

  /** Empty selections notify exactly once and process nothing. */
  static void emptyRange() {
    byte[] bytes = pcm(8);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 2);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setFrameRange(2, 2);
    dispatcher.run();
    check(recorder.spans.isEmpty(), "empty selection must not process");
    check(recorder.finished == 1 && !input.closed, "empty selection notifies once and keeps input open");
  }

  /** The caller must be able to keep reading the very same input after the selection. */
  static void continueAfterSelection() throws IOException {
    byte[] bytes16 = pcm(16);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes16, 3);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.setZeroPadFirstBuffer(false);
    dispatcher.setZeroPadLastBuffer(false);
    dispatcher.setFrameRange(4, 9);
    dispatcher.run();

    check(recorder.spans.size() == 2, "continue windows: " + recorder.spans.size());
    checkSpan(recorder.spans.get(1), 6, 6, 9, 8, 9, "continue last window");
    check(!input.closed, "input stays open after selection");

    // The dispatcher read exactly through frame 9, so the next read is pool frame 9.
    // This byte-limited stream needs three reads to deliver 8 bytes, but must never
    // return bytes from before frame 9.
    byte[] pool = new byte[8];
    int read = 0;
    while (read < pool.length) {
      int chunk = input.read(pool, read, pool.length - read);
      check(chunk > 0, "caller can continue reading PCM after selection");
      read += chunk;
    }
    check(read == pool.length, "caller read a full frame pair, got " + read + " bytes");
    int firstSample = (pool[0] & 0xFF) | ((pool[1] & 0xFF) << 8);
    check(firstSample == 1000 + 9, "caller continues at frame 9, got sample " + firstSample);
  }

  /** Without an explicit range the dispatcher keeps the legacy behavior and no span. */
  static void legacyMode() {
    byte[] bytes = pcm(10);
    Recorder recorder = new Recorder();
    LimitedInput input = new LimitedInput(bytes, 2);
    AudioDispatcher dispatcher = dispatcher(new UniversalAudioInputStream(input, FORMAT), recorder);
    dispatcher.run();

    check(dispatcher.secondsProcessed() > 0f, "legacy clock advances");
    check(recorder.spans.stream().allMatch(span -> span == null), "no frame span without range");
    check(recorder.finished == 1 && input.closed, "legacy mode closes input once");
    check(dispatcher.isStopped(), "legacy mode stopped");
  }

  /** Mutual exclusion and late configuration are rejected. */
  static void configurationRules() {
    AudioDispatcher a = new AudioDispatcher(new UniversalAudioInputStream(new ByteArrayInputStream(pcm(8)), FORMAT), 4, 2);
    a.skip(0.5);
    try {
      a.setFrameRange(0, 4);
      throw new AssertionError("setFrameRange() after skip() should fail");
    } catch (IllegalStateException expected) {
      // expected
    }

    AudioDispatcher b = new AudioDispatcher(new UniversalAudioInputStream(new ByteArrayInputStream(pcm(8)), FORMAT), 4, 2);
    b.setFrameRange(0, 4);
    try {
      b.skip(0.5);
      throw new AssertionError("skip() after setFrameRange() should fail");
    } catch (IllegalStateException expected) {
      // expected
    }

    AudioDispatcher c = new AudioDispatcher(new UniversalAudioInputStream(new ByteArrayInputStream(pcm(8)), FORMAT), 4, 2);
    c.setFrameRange(2, 2);
    c.run();
    try {
      c.setFrameRange(0, 4);
      throw new AssertionError("setFrameRange() after run() should fail");
    } catch (IllegalStateException expected) {
      // expected
    }

    AudioDispatcher d = new AudioDispatcher(new UniversalAudioInputStream(new ByteArrayInputStream(pcm(8)), FORMAT), 4, 2);
    try {
      d.setFrameRange(5, 4);
      throw new AssertionError("reversed range should fail");
    } catch (IllegalArgumentException expected) {
      // expected
    }
    try {
      d.setFrameRange(-1, 4);
      throw new AssertionError("negative start should fail");
    } catch (IllegalArgumentException expected) {
      // expected
    }
  }

  /** A trailing partial PCM frame is an input error, not a shorter window. */
  static void partialFrameIsError() {
    byte[] odd = new byte[2 * 8 + 1];
    System.arraycopy(pcm(8), 0, odd, 0, 16);
    odd[16] = 7;
    Recorder recorder = new Recorder();
    AudioDispatcher dispatcher = dispatcher(
        new UniversalAudioInputStream(new ByteArrayInputStream(odd), FORMAT), recorder);
    dispatcher.setFrameRange(0, 100);
    try {
      dispatcher.run();
      throw new AssertionError("trailing partial frame should be reported");
    } catch (Error expected) {
      check(recorder.spans.size() == 3, "complete windows before the bad tail: " + recorder.spans.size());
    }
  }

  public static void main(String[] args) throws Exception {
    firstWindowPadding();
    halfTail();
    overlapOnlyTail();
    shortReads();
    earlyEof();
    emptyRange();
    continueAfterSelection();
    legacyMode();
    configurationRules();
    partialFrameIsError();
    System.out.println("CLIP_WINDOWS_COMPLETE");
    System.out.printf("CLIP_WINDOWS cases=10 padded=1 short_tail=1 overlap_only=1 short_reads=1 eof=1 continue=1 empty=1 legacy=1%n");
  }
}
