import be.tarsos.dsp.AudioDispatcher;
import be.tarsos.dsp.AudioEvent;
import be.tarsos.dsp.AudioProcessor;
import be.tarsos.dsp.FrameSpan;
import be.tarsos.dsp.io.TarsosDSPAudioFormat;
import be.tarsos.dsp.io.UniversalAudioInputStream;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;

/**
 * Regression checks for the explicit frame range support of the
 * AudioDispatcher. Run with assertions enabled.
 */
public class TaskRegression {

    /** A 16 bit mono stream with a known sample value for every frame. */
    static final class Samples extends InputStream {
        private final byte[] bytes;
        private int position;
        private final int chunk;
        int reads;
        int bytesRead;
        boolean closed;

        Samples(int frames, int chunk) {
            bytes = new byte[frames * 2];
            for (int i = 0; i < frames; i++) {
                int value = 1000 + i;
                bytes[2 * i] = (byte) value;
                bytes[2 * i + 1] = (byte) (value >> 8);
            }
            this.chunk = chunk;
        }

        @Override
        public synchronized int read() {
            if (position >= bytes.length) {
                return -1;
            }
            return bytes[position++] & 0xFF;
        }

        @Override
        public synchronized int read(byte[] b, int off, int len) {
            if (closed) {
                throw new IllegalStateException("input was read after it was closed");
            }
            if (position >= bytes.length) {
                return -1;
            }
            int amount = Math.min(Math.min(len, chunk), bytes.length - position);
            System.arraycopy(bytes, position, b, off, amount);
            position += amount;
            reads++;
            bytesRead += amount;
            return amount;
        }

        @Override
        public void close() throws IOException {
            closed = true;
            super.close();
        }

        int nextByte() {
            if (position >= bytes.length) {
                return -1;
            }
            return bytes[position++] & 0xFF;
        }
    }

    static final class Recorder implements AudioProcessor {
        final List<FrameSpan> spans = new ArrayList<>();
        final List<float[]> buffers = new ArrayList<>();
        int finished;
        boolean processAfterFinish;

        @Override
        public boolean process(AudioEvent event) {
            if (finished > 0) {
                processAfterFinish = true;
            }
            spans.add(event.getFrameSpan());
            buffers.add(event.getFloatBuffer().clone());
            return true;
        }

        @Override
        public void processingFinished() {
            finished++;
        }
    }

    static TarsosDSPAudioFormat format() {
        return new TarsosDSPAudioFormat(8000, 16, 1, true, false);
    }

    static AudioDispatcher dispatcher(InputStream input, int bufferSize, int overlap) {
        return new AudioDispatcher(new UniversalAudioInputStream(input, format()), bufferSize, overlap);
    }

    static void check(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    static void span(FrameSpan have, long windowStart, long validFrom, long validTo, long newFrom, long newTo) {
        FrameSpan want = new FrameSpan(windowStart, validFrom, validTo, newFrom, newTo);
        check(want.equals(have), "expected " + want + " but was " + have);
    }

    static float sample(float[] buffer, int frameField) {
        return buffer[frameField];
    }

    /** Absolute frame that the given array position represents. */
    static long absolute(FrameSpan span, int position) {
        return span.windowStart() + position;
    }

    public static void main(String[] args) {
        firstWindowZeroPadded();
        halfTailWindow();
        onlyOverlapNoNewSamples();
        shortReadingStream();
        continueAfterSelection();
        emptySelection();
        explicitStopKeepsInputOpen();
        legacyModeReturnsNullSpan();
        System.out.println("CLIP_WINDOWS_COMPLETE");
    }

    /**
     * The selection starts at frame 3, not on the step grid: the first window
     * is padded with two zero frames and must not contain earlier input.
     */
    static void firstWindowZeroPadded() {
        Samples input = new Samples(13, 3);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setZeroPadFirstBuffer(true);
        dispatcher.setFrameRange(3, 8);
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();

        check(recorder.finished == 1, "finished once");
        check(recorder.spans.size() == 3, "three windows but got " + recorder.spans.size());
        span(recorder.spans.get(0), 1, 3, 5, 3, 5);
        span(recorder.spans.get(1), 3, 3, 7, 5, 7);
        span(recorder.spans.get(2), 5, 5, 8, 7, 8);

        // Array position 0 and 1 are the padding, position 2 holds frame 3.
        float[] first = recorder.buffers.get(0);
        check(sample(first, 0) == 0 && sample(first, 1) == 0, "first window leading zero padding");
        check(Math.round(sample(first, 2) * 32767) == 1003, "first window starts at frame 3");
        check(Math.round(sample(first, 3) * 32767) == 1004, "first window second sample is frame 4");

        // No sample outside the selection may leak into a buffer.
        for (int w = 0; w < recorder.spans.size(); w++) {
            FrameSpan s = recorder.spans.get(w);
            for (int i = 0; i < recorder.buffers.get(w).length; i++) {
                long frame = absolute(s, i);
                if (frame < s.validFrom() || frame >= s.validTo()) {
                    check(sample(recorder.buffers.get(w), i) == 0f,
                            "position " + i + " of window " + w + " outside the valid range must be zero");
                }
            }
        }
        check(!input.closed, "frame range mode must not close the input");
    }

    /**
     * The selection ends with half a window; the buffer keeps its shape and
     * the tail is zero padding, not input.
     */
    static void halfTailWindow() {
        Samples input = new Samples(13, 7);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setZeroPadFirstBuffer(true);
        dispatcher.setZeroPadLastBuffer(true);
        dispatcher.setFrameRange(3, 8);
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();

        check(recorder.spans.size() == 3, "three windows but got " + recorder.spans.size());
        span(recorder.spans.get(0), 1, 3, 5, 3, 5);
        span(recorder.spans.get(1), 3, 3, 7, 5, 7);
        // Window 3 covers [5, 9): frames 5, 6 and 7 are valid, 8 is padding.
        span(recorder.spans.get(2), 5, 5, 8, 7, 8);
        check(recorder.buffers.get(2).length == 4, "last buffer keeps its length when zero padded");
        check(audioOf(recorder.buffers.get(2), 2) == 1007, "last real frame");
        check(sample(recorder.buffers.get(2), 3) == 0f, "tail padding is zero");
        check(recorder.finished == 1, "finished once");
    }

    /**
     * The range end lies inside the overlap of the last window: there is no
     * new source frame at all, so no additional window is dispatched. This
     * also checks that no frame is reported twice through newFrom/newTo.
     */
    static void onlyOverlapNoNewSamples() {
        Samples input = new Samples(13, 2);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setZeroPadFirstBuffer(true);
        dispatcher.setFrameRange(3, 7);
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();

        // Windows: [3,5), [5,7) and nothing more even though window 3 would
        // still overlap [5,7).
        check(recorder.spans.size() == 2, "two windows but got " + recorder.spans.size());
        span(recorder.spans.get(0), 1, 3, 5, 3, 5);
        span(recorder.spans.get(1), 3, 3, 7, 5, 7);

        long newTotal = 0;
        for (FrameSpan s : recorder.spans) {
            newTotal += s.newTo() - s.newFrom();
        }
        check(newTotal == 4, "only the four selected frames may be new, was " + newTotal);
        check(input.nextByte() == (1000 + 7) % 256, "the stream must not be read beyond the selection");
    }

    /** A stream that returns at most three bytes per read. */
    static void shortReadingStream() throws AssertionError {
        Samples input = new Samples(20, 3);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setZeroPadFirstBuffer(true);
        dispatcher.setFrameRange(3, 9);
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();

        check(recorder.spans.size() == 3, "three windows but got " + recorder.spans.size());
        check(recorder.finished == 1, "finished once");
        check(recorder.spans.get(0).newFrom() == 3, "first new frame");
        check(recorder.spans.get(2).newTo() == 9, "last new frame");
        check(audioOf(recorder.buffers.get(0), 2) == 1003, "short reads must be assembled into frames");
    }

    static int audioOf(float[] buffer, int position) {
        return Math.round(buffer[position] * 32767);
    }

    /** The caller can keep reading the PCM after the selection. */
    static void continueAfterSelection() {
        Samples input = new Samples(30, 2);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setZeroPadFirstBuffer(true);
        dispatcher.setFrameRange(10, 16);
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();

        check(!input.closed, "the dispatcher must not close the input");
        check(recorder.spans.size() == 3, "three windows but got " + recorder.spans.size());
        // The dispatcher reads exactly up to frame 16. The next PCM frame has
        // to be frame 16, not something that was consumed by the selection.
        check(input.nextByte() == (1000 + 16) % 256, "the next byte after the selection is frame 16");
    }

    static void emptySelection() {
        Samples input = new Samples(10, 2);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setFrameRange(5, 5);
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();
        check(recorder.spans.isEmpty(), "an empty selection must not dispatch");
        check(recorder.finished == 1, "finished once");
        check(!input.closed, "input stays open");
        check(input.nextByte() == (1000 + 5) % 256, "nothing read for an empty selection");
    }

    /** Stopping from a processor keeps the input open and finishes once. */
    static void explicitStopKeepsInputOpen() {
        Samples input = new Samples(30, 2);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.setFrameRange(2, 20);
        dispatcher.addAudioProcessor(new AudioProcessor() {
            @Override
            public boolean process(AudioEvent event) {
                recorder.process(event);
                dispatcher.stop();
                return false;
            }

            @Override
            public void processingFinished() {
                recorder.processingFinished();
            }
        });
        dispatcher.run();
        check(recorder.finished == 1, "processingFinished exactly once when stopping explicitly");
        check(recorder.spans.size() == 1, "stopping ends dispatching");
        check(!input.closed, "explicit stop in frame range mode must keep the input open");
        check(input.nextByte() == 1006 % 256, "the next unread frame follows the dispatched one");
    }

    /** Without a frame range the original behavior is preserved. */
    static void legacyModeReturnsNullSpan() {
        Samples input = new Samples(10, 3);
        AudioDispatcher dispatcher = dispatcher(input, 4, 2);
        Recorder recorder = new Recorder();
        dispatcher.addAudioProcessor(recorder);
        dispatcher.run();
        check(!recorder.spans.isEmpty(), "legacy mode still dispatches");
        for (FrameSpan span : recorder.spans) {
            check(span == null, "legacy mode reports a null frame span");
        }
        check(recorder.finished == 1, "finished once");
        check(input.closed, "legacy mode keeps closing the input");
    }
}
