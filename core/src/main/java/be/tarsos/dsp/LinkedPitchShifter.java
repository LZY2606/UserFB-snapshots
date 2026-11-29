package be.tarsos.dsp;

import java.util.Arrays;
import java.util.Map;
import java.util.TreeMap;

import be.tarsos.dsp.util.PhaseVocoderCore;
import be.tarsos.dsp.util.fft.FloatFFT;

/**
 * A multi channel phase vocoder that shifts the pitch of all channels of an
 * interleaved PCM stream by the same factor while preserving the inter channel
 * (panning) relationships.
 *
 * <h2>Why a linked phase vocoder?</h2>
 * <p>
 * A naive multi channel pitch shifter runs one independent mono phase vocoder
 * per channel. Every mono vocoder then accumulates its own phase history and the
 * relative phase between channels (which is what determines the stereo image)
 * drifts apart. This implementation instead keeps, for every source bin
 * {@code k}, the full complex vector {@code X_m[k,c]} of all channels, and
 * estimates a single phase advance per source bin from the cross channel
 * complex inner product
 * </p>
 *
 * <pre>
 *   sum_c X_m[k,c] * conj(X_(m-1)[k,c])
 * </pre>
 *
 * <p>
 * That advance is unwrapped around the expected advance
 * {@code 2*pi*k*hop/fftSize}. A single shared extra rotation per source bin is
 * accumulated as {@code (factor-1) * unwrappedAdvance} and applied to every
 * channel with the same complex rotation. Because the same rotation is applied
 * to all channels, the complex amplitude ratio and phase difference between
 * channels are preserved exactly. Source bins are then moved to
 * {@code floor(k*factor)} with complex accumulation on collisions; contributions
 * above the real spectrum Nyquist are dropped.
 * </p>
 *
 * <h2>Reconstruction</h2>
 * <p>
 * A periodic Hann window is applied for analysis and synthesis and the overlap
 * add result is normalised by the actual sum of squared windows for each output
 * frame. No special case is used for a factor of one: the same synthesis path
 * reconstructs the input (to within floating point accuracy), including short
 * fragments and impulses at the very start and end of the stream.
 * </p>
 *
 * <h2>Streaming</h2>
 * <p>
 * Input and output are interleaved {@code float} PCM with {@link #getChannels()}
 * channels. Offsets are expressed in array elements, while {@code frames} and
 * {@code capacity} count complete audio frames. A single
 * {@link #process(float[], int, int, float[], int, int, boolean)} call may consume
 * only part of the supplied input and may produce only part of the available
 * output; the unconsumed suffix stays with the caller. The processing order of
 * the internal windows only depends on the whole frame clock, so any partitioning
 * of the input into chunks produces bit identical results.
 * </p>
 *
 * <p>
 * The pitch factor schedule is configured with
 * {@link #setFactorAt(long, double)} before the first non empty input arrives.
 * Window starts below zero (the pre-roll needed for exact reconstruction of the
 * first samples) use the factor configured at frame zero.
 * </p>
 */
public final class LinkedPitchShifter {

	/**
	 * The result of a single streaming step. All counts are in complete audio
	 * frames.
	 */
	public static final class Result {
		/** Number of input frames consumed by this call. */
		public final int consumed;
		/** Number of output frames produced by this call. */
		public final int produced;
		/** True when the stream has finished and no more output will follow. */
		public final boolean done;

		public Result(int consumed, int produced, boolean done) {
			this.consumed = consumed;
			this.produced = produced;
			this.done = done;
		}
	}

	private static final double MIN_FACTOR = 0.5;
	private static final double MAX_FACTOR = 2.0;

	private final double sampleRate;
	private final int channels;
	private final int fftSize;
	private final int hop;
	private final int overlapFactor;
	private final int bands;

	private final FloatFFT fft;
	private final float[] window;

	/** Pitch factor schedule, keyed by synthesis window start frame. */
	private final TreeMap<Long, Double> factorSchedule = new TreeMap<Long, Double>();

	private final float[][] previousReal;
	private final float[][] previousImaginary;
	private final float[][] currentReal;
	private final float[][] currentImaginary;
	private final float[][] targetReal;
	private final float[][] targetImaginary;
	private final double[] rotation;
	private boolean hasPreviousWindow;

	// Interleaved input ring, indexed by absolute input frame.
	private final float[] inputRing;
	private final int inputRingMask;
	private final int inputLimit;

	// Interleaved output ring, indexed by absolute output frame.
	private final float[] outputRing;
	private final int outputRingMask;
	private final int outputRingFrames;

	// Overlap add accumulator and per frame squared window normalisation. The
	// accumulator is a linear buffer covering the batch of absolute samples
	// currently being finalised; it only holds one batch worth of audio.
	private final float[] overlapAdd;
	private final double[] overlapNorm;
	private long overlapBase;

	private final float[] frameScratch;

	private long inputTotal;
	private long keepFrom;
	private long nextWindow;
	private long renderedTotal;
	private long deliveredTotal;

	private boolean started;
	private boolean eofLatched;
	private boolean done;
	private long totalInputAtEof;

	/**
	 * Creates a linked pitch shifter.
	 *
	 * @param sampleRate the sample rate in Hz (44.1 kHz and 48 kHz are the
	 *                   intended rates, any positive rate is accepted)
	 * @param channels   the number of interleaved channels
	 * @param fftSize    the FFT / window size; the supported sizes are 1024 and
	 *                   2048
	 * @param hop        the hop size; the supported pairs are 1024/256 and
	 *                   2048/512. The hop must divide the FFT size.
	 * @throws IllegalArgumentException if the configuration is invalid
	 */
	public LinkedPitchShifter(double sampleRate, int channels, int fftSize, int hop) {
		if (!Double.isFinite(sampleRate) || sampleRate <= 0) {
			throw new IllegalArgumentException("sampleRate must be positive and finite");
		}
		if (channels <= 0) {
			throw new IllegalArgumentException("channels must be positive");
		}
		if (fftSize <= 1) {
			throw new IllegalArgumentException("fftSize must be greater than one");
		}
		if ((fftSize & 1) != 0) {
			throw new IllegalArgumentException("fftSize must be even");
		}
		if (hop <= 0 || hop >= fftSize) {
			throw new IllegalArgumentException("hop must be positive and smaller than fftSize");
		}
		if (fftSize % hop != 0) {
			throw new IllegalArgumentException("hop must divide fftSize");
		}
		this.sampleRate = sampleRate;
		this.channels = channels;
		this.fftSize = fftSize;
		this.hop = hop;
		this.overlapFactor = fftSize / hop;
		this.bands = fftSize / 2 + 1;

		this.fft = new FloatFFT(fftSize);
		this.window = PhaseVocoderCore.periodicHannWindow(fftSize);

		this.previousReal = new float[channels][bands];
		this.previousImaginary = new float[channels][bands];
		this.currentReal = new float[channels][bands];
		this.currentImaginary = new float[channels][bands];
		this.targetReal = new float[channels][bands];
		this.targetImaginary = new float[channels][bands];
		this.rotation = new double[bands];

		this.inputLimit = fftSize + 2 * hop;
		final int inputRingFrames = nextPowerOfTwo(inputLimit + hop + 1);
		this.inputRing = new float[inputRingFrames * channels];
		this.inputRingMask = inputRingFrames - 1;

		this.outputRingFrames = nextPowerOfTwo(fftSize + 4 * hop);
		this.outputRing = new float[outputRingFrames * channels];
		this.outputRingMask = outputRingFrames - 1;

		final int overlapBufferFrames = nextPowerOfTwo(fftSize + 2 * hop);
		this.overlapAdd = new float[overlapBufferFrames * channels];
		this.overlapNorm = new double[overlapBufferFrames];

		this.frameScratch = new float[fftSize];

		this.nextWindow = -(overlapFactor - 1);
	}

	private static int nextPowerOfTwo(int value) {
		int result = 1;
		while (result < value) {
			result <<= 1;
		}
		return result;
	}

	public double getSampleRate() {
		return sampleRate;
	}

	public int getChannels() {
		return channels;
	}

	public int getFftSize() {
		return fftSize;
	}

	public int getHop() {
		return hop;
	}

	/**
	 * Schedules a pitch factor change. The factor becomes active for synthesis
	 * windows whose start equals {@code frame}. Windows that already started keep
	 * the factor they were started with. The schedule must be configured before
	 * the first non empty input is supplied.
	 *
	 * @param frame  the synthesis window start in frames; non negative and a
	 *               multiple of the hop size
	 * @param factor the pitch factor in {@code [0.5, 2]}
	 * @throws IllegalArgumentException if {@code frame} or {@code factor} is
	 *                                  invalid; the state is unchanged
	 * @throws IllegalStateException    if streaming has already started
	 */
	public void setFactorAt(long frame, double factor) {
		if (frame < 0) {
			throw new IllegalArgumentException("frame must be non negative");
		}
		if (frame % hop != 0) {
			throw new IllegalArgumentException("frame must be a multiple of the hop size");
		}
		if (!Double.isFinite(factor) || factor < MIN_FACTOR || factor > MAX_FACTOR) {
			throw new IllegalArgumentException("factor must be finite and in [0.5, 2]");
		}
		if (started) {
			throw new IllegalStateException("the pitch factor schedule can only be set before streaming starts");
		}
		factorSchedule.put(frame, factor);
	}

	private double factorForWindowStart(long start) {
		final Map.Entry<Long, Double> entry = factorSchedule.floorEntry(Math.max(0L, start));
		return entry == null ? 1.0 : entry.getValue();
	}

	/** Total number of input frames accepted so far. */
	public long getInputFrames() {
		return inputTotal;
	}

	/** Total number of output frames delivered so far. */
	public long getOutputFrames() {
		return deliveredTotal;
	}

	/**
	 * Clears all audio, phase, end of input and counter state. The configuration
	 * and the pitch factor schedule are retained.
	 */
	public void reset() {
		inputTotal = 0;
		keepFrom = 0;
		nextWindow = -(overlapFactor - 1);
		renderedTotal = 0;
		deliveredTotal = 0;
		overlapBase = 0;
		started = false;
		eofLatched = false;
		done = false;
		totalInputAtEof = 0;
		hasPreviousWindow = false;

		Arrays.fill(inputRing, 0f);
		Arrays.fill(outputRing, 0f);
		Arrays.fill(overlapAdd, 0f);
		Arrays.fill(overlapNorm, 0d);
		Arrays.fill(rotation, 0d);
		for (int c = 0; c < channels; c++) {
			Arrays.fill(previousReal[c], 0f);
			Arrays.fill(previousImaginary[c], 0f);
		}
	}

	/**
	 * Streams interleaved PCM through the pitch shifter.
	 *
	 * @param input        interleaved input samples; may be {@code null} when
	 *                     {@code frames == 0}
	 * @param inputOffset  offset in array elements of the first input sample
	 * @param frames       number of complete input frames available
	 * @param output       interleaved output buffer; may be {@code null} when
	 *                     {@code capacity == 0}
	 * @param outputOffset offset in array elements of the first output sample
	 * @param capacity     number of complete output frames that fit in
	 *                     {@code output}
	 * @param endOfInput   true if this is the last input the caller will provide
	 * @return the number of consumed and produced frames and the completion flag
	 * @throws IllegalArgumentException if counts or array ranges are invalid
	 * @throws IllegalStateException    if non empty input is supplied after the
	 *                                  end of the stream
	 */
	public Result process(float[] input, int inputOffset, int frames,
			float[] output, int outputOffset, int capacity, boolean endOfInput) {
		if (inputOffset < 0 || outputOffset < 0 || frames < 0 || capacity < 0) {
			throw new IllegalArgumentException("offsets, frames and capacity must be non negative");
		}
		if (frames > 0 && input == null) {
			throw new IllegalArgumentException("input must not be null when frames > 0");
		}
		if (capacity > 0 && output == null) {
			throw new IllegalArgumentException("output must not be null when capacity > 0");
		}
		if (input != null
				&& (long) inputOffset + (long) frames * (long) channels > (long) input.length) {
			throw new IllegalArgumentException("input range exceeds the array");
		}
		if (output != null
				&& (long) outputOffset + (long) capacity * (long) channels > (long) output.length) {
			throw new IllegalArgumentException("output range exceeds the array");
		}
		if (eofLatched && frames > 0) {
			throw new IllegalStateException("cannot accept input after the end of the stream");
		}
		if (capacity == 0) {
			return new Result(0, 0, done);
		}

		int consumed = 0;
		int produced = 0;

		while (true) {
			boolean progress = false;

			// Deliver buffered output first.
			if (produced < capacity) {
				final long available = renderedTotal - deliveredTotal;
				if (available > 0) {
					final int count = (int) Math.min((long) (capacity - produced), available);
					copyOut(output, outputOffset + produced * channels, count);
					deliveredTotal += count;
					produced += count;
					progress = true;
				}
			}

			// Accept input while the input ring has room.
			if (consumed < frames) {
				final int free = inputLimit - (int) (inputTotal - keepFrom);
				if (free > 0) {
					final int count = Math.min(frames - consumed, free);
					copyIn(input, inputOffset + consumed * channels, count);
					inputTotal += count;
					consumed += count;
					started = true;
					progress = true;
				}
			}

			if (endOfInput && !eofLatched && consumed == frames) {
				latchEndOfInput();
			}

			// Process every window that has all of its input available.
			while (canProcessNextWindow() && outputFree() >= hop) {
				processWindow(nextWindow);
				nextWindow++;
				keepFrom = Math.max(0L, nextWindow * (long) hop);
				progress = true;
			}

			if (!progress) {
				break;
			}
		}

		if (eofLatched && deliveredTotal >= totalInputAtEof && renderedTotal >= totalInputAtEof) {
			done = true;
		}
		return new Result(consumed, produced, done);
	}

	private void latchEndOfInput() {
		eofLatched = true;
		totalInputAtEof = inputTotal;
		started = true;
		if (totalInputAtEof == 0) {
			done = true;
		}
	}

	private int outputFree() {
		return outputRingFrames - (int) (renderedTotal - deliveredTotal);
	}

	private long lastWindowIndex(long totalFrames) {
		return (totalFrames - 1) / hop;
	}

	private boolean canProcessNextWindow() {
		if (eofLatched) {
			return totalInputAtEof > 0 && nextWindow <= lastWindowIndex(totalInputAtEof);
		}
		return nextWindow * (long) hop + (long) fftSize <= inputTotal;
	}

	private void copyIn(float[] input, int sourceOffset, int count) {
		for (int i = 0; i < count; i++) {
			final long absolute = inputTotal + i;
			final int ringBase = (int) (absolute & inputRingMask) * channels;
			final int sourceBase = sourceOffset + i * channels;
			for (int c = 0; c < channels; c++) {
				inputRing[ringBase + c] = input[sourceBase + c];
			}
		}
	}

	private void copyOut(float[] output, int destinationOffset, int count) {
		for (int i = 0; i < count; i++) {
			final long absolute = deliveredTotal + i;
			final int ringBase = (int) (absolute & outputRingMask) * channels;
			final int destinationBase = destinationOffset + i * channels;
			for (int c = 0; c < channels; c++) {
				output[destinationBase + c] = outputRing[ringBase + c];
			}
		}
	}

	private void processWindow(long windowIndex) {
		final long start = windowIndex * (long) hop;
		final double factor = factorForWindowStart(start);
		final long realLimit = eofLatched ? totalInputAtEof : inputTotal;

		// ---------- analysis: windowed FFT of every channel ----------
		for (int c = 0; c < channels; c++) {
			for (int n = 0; n < fftSize; n++) {
				final long absolute = start + n;
				final float sample;
				if (absolute >= 0 && absolute < inputTotal) {
					sample = inputRing[(int) (absolute & inputRingMask) * channels + c];
				} else {
					sample = 0f;
				}
				frameScratch[n] = window[n] * sample;
			}
			fft.realForward(frameScratch);
			PhaseVocoderCore.unpackComplexSpectrum(frameScratch, currentReal[c], currentImaginary[c]);
		}

		// ---------- phase advance and shared per source rotation ----------
		for (int k = 0; k < bands; k++) {
			if (!hasPreviousWindow || k == 0 || k == bands - 1) {
				// The first window has no history, and DC / Nyquist are real
				// quantities that must never be rotated.
				rotation[k] = 0.0;
				continue;
			}
			final double expected = PhaseVocoderCore.expectedAdvance(k, hop, fftSize);
			double advance = expected;
			double crossReal = 0.0;
			double crossImaginary = 0.0;
			for (int c = 0; c < channels; c++) {
				final double re = currentReal[c][k];
				final double im = currentImaginary[c][k];
				final double pre = previousReal[c][k];
				final double pim = previousImaginary[c][k];
				crossReal += re * pre + im * pim;
				crossImaginary += im * pre - re * pim;
			}
			if (crossReal != 0.0 || crossImaginary != 0.0) {
				advance = PhaseVocoderCore.unwrapAdvance(Math.atan2(crossImaginary, crossReal), expected);
			}
			rotation[k] = PhaseVocoderCore.wrapToPi(rotation[k] + (factor - 1.0) * advance);
		}

		// ---------- mapping with complex accumulation ----------
		for (int c = 0; c < channels; c++) {
			Arrays.fill(targetReal[c], 0f);
			Arrays.fill(targetImaginary[c], 0f);
		}
		for (int k = 0; k < bands; k++) {
			final int target = (int) Math.floor(k * factor);
			if (target >= bands) {
				continue;
			}
			final double cos = Math.cos(rotation[k]);
			final double sin = Math.sin(rotation[k]);
			for (int c = 0; c < channels; c++) {
				final double re = currentReal[c][k];
				final double im = currentImaginary[c][k];
				targetReal[c][target] += (float) (re * cos - im * sin);
				targetImaginary[c][target] += (float) (re * sin + im * cos);
			}
		}

		// ---------- synthesis, windowing and overlap add ----------
		final int from = (int) Math.max(0L, overlapBase - start);
		final int to = (int) Math.min(fftSize, realLimit - start);
		if (from < to) {
			final int offset = (int) (start + from - overlapBase);
			for (int c = 0; c < channels; c++) {
				Arrays.fill(frameScratch, 0f);
				frameScratch[0] = targetReal[c][0];
				frameScratch[1] = targetReal[c][bands - 1];
				for (int k = 1; k < bands - 1; k++) {
					frameScratch[2 * k] = targetReal[c][k];
					frameScratch[2 * k + 1] = targetImaginary[c][k];
				}
				fft.realInverse(frameScratch, true);
				PhaseVocoderCore.overlapAddScaled(overlapAdd, offset * channels + c, channels,
						frameScratch, window, from, to, 1f);
			}
			PhaseVocoderCore.accumulateWindowPower(overlapNorm, offset, 1, window, from, to);
		}

		// Keep the current spectrum as history for the next window.
		for (int c = 0; c < channels; c++) {
			System.arraycopy(currentReal[c], 0, previousReal[c], 0, bands);
			System.arraycopy(currentImaginary[c], 0, previousImaginary[c], 0, bands);
		}
		hasPreviousWindow = true;

		// ---------- finalise samples whose last contributing window is done ----------
		final long end = Math.min((windowIndex + 1) * (long) hop, realLimit);
		while (renderedTotal < end) {
			final int local = (int) (renderedTotal - overlapBase);
			final int outputBase = (int) (renderedTotal & outputRingMask) * channels;
			PhaseVocoderCore.normalizeFrame(overlapAdd, local * channels, 1, overlapNorm, local, 0,
					outputRing, outputBase, 1, channels);
			for (int c = 0; c < channels; c++) {
				overlapAdd[local * channels + c] = 0f;
			}
			overlapNorm[local] = 0.0;
			renderedTotal++;
		}
		// Discard finalised samples from the front of the linear accumulator.
		if (renderedTotal > overlapBase) {
			shiftOverlapBuffer();
		}
	}

	private void shiftOverlapBuffer() {
		final int drop = (int) (renderedTotal - overlapBase);
		final int remaining = overlapNorm.length - drop;
		if (remaining > 0) {
			System.arraycopy(overlapAdd, drop * channels, overlapAdd, 0, remaining * channels);
			System.arraycopy(overlapNorm, drop, overlapNorm, 0, remaining);
		}
		Arrays.fill(overlapAdd, Math.max(0, remaining) * channels, overlapAdd.length, 0f);
		Arrays.fill(overlapNorm, Math.max(0, remaining), overlapNorm.length, 0d);
		overlapBase = renderedTotal;
	}
}
