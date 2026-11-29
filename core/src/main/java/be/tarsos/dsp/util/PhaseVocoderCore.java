package be.tarsos.dsp.util;

/**
 * Shared building blocks for STFT based phase vocoders.
 *
 * <p>
 * The routines in this class are used by both {@link be.tarsos.dsp.PitchShifter}
 * (the original single channel, Bernsee style phase vocoder) and
 * {@link be.tarsos.dsp.LinkedPitchShifter} (the multi channel phase vocoder with a
 * shared inter channel phase model). They cover the pieces both implementations
 * need to agree on:
 * </p>
 *
 * <ul>
 * <li>packing and unpacking the real FFT spectrum layout defined by
 * {@link be.tarsos.dsp.util.fft.FloatFFT} ({@code a[0] = Re[0]},
 * {@code a[1] = Re[N/2]}, {@code a[2k] = Re[k]}, {@code a[2k+1] = Im[k]}),</li>
 * <li>the expected phase advance between two adjacent analysis windows and the
 * principal value wrapping used for phase unwrapping,</li>
 * <li>the periodic Hann analysis/synthesis window and the windowed overlap add
 * reconstruction.</li>
 * </ul>
 *
 * <p>
 * The methods are stateless, allocation free and only use {@code float} /
 * {@code double} arithmetic from the standard library.
 * </p>
 */
public final class PhaseVocoderCore {

	private PhaseVocoderCore() {
	}

	/**
	 * Creates a periodic Hann window of the requested length. A periodic Hann
	 * window is used (the denominator is {@code length}, not {@code length-1})
	 * so that the window is exactly periodic and the squared windows sum to a
	 * constant with the usual 75% overlap.
	 *
	 * @param length the window length (the FFT size)
	 * @return the window coefficients
	 */
	public static float[] periodicHannWindow(int length) {
		if (length <= 0) {
			throw new IllegalArgumentException("window length must be positive");
		}
		final float[] window = new float[length];
		for (int i = 0; i < length; i++) {
			window[i] = (float) (-.5 * Math.cos(2. * Math.PI * (double) i / (double) length) + .5);
		}
		return window;
	}

	/**
	 * Multiplies a real signal with a window in place.
	 *
	 * @param data   the signal, modified in place
	 * @param window the window coefficients; must be at least as long as
	 *               {@code data}
	 */
	public static void applyWindowInPlace(float[] data, float[] window) {
		applyWindowInPlace(data, window, data.length);
	}

	/**
	 * Multiplies the first {@code length} samples of a real signal with a
	 * window in place.
	 *
	 * @param data   the signal, modified in place
	 * @param window the window coefficients; must be at least as long as
	 *               {@code length}
	 * @param length the number of samples to window
	 */
	public static void applyWindowInPlace(float[] data, float[] window, int length) {
		for (int i = 0; i < length; i++) {
			data[i] = window[i] * data[i];
		}
	}

	/**
	 * Unpacks a half spectrum as produced by
	 * {@link be.tarsos.dsp.util.fft.FloatFFT#realForward(float[])} into separate
	 * real and imaginary arrays. The resulting arrays are
	 * {@code fftSize / 2 + 1} long, unlike the interleaved input that stores the
	 * Nyquist bin separately at index 1.
	 *
	 * @param fftData the packed half spectrum (length {@code fftSize})
	 * @param real    output real parts (length {@code fftSize / 2 + 1})
	 * @param imag    output imaginary parts (length {@code fftSize / 2 + 1})
	 */
	public static void unpackComplexSpectrum(float[] fftData, float[] real, float[] imag) {
		final int bands = real.length;
		real[0] = fftData[0];
		imag[0] = 0f;
		real[bands - 1] = fftData[1];
		imag[bands - 1] = 0f;
		for (int k = 1; k < bands - 1; k++) {
			real[k] = fftData[2 * k];
			imag[k] = fftData[2 * k + 1];
		}
	}

	/**
	 * Unpacks a packed half spectrum into magnitude and phase, using the exact
	 * convention of
	 * {@link be.tarsos.dsp.util.fft.FFT#powerAndPhaseFromFFT(float[], float[], float[])}.
	 * This is the convention the original {@code PitchShifter} was written
	 * against, so it is kept bit compatible.
	 *
	 * @param fftData   the packed half spectrum
	 * @param magnitude output magnitudes (length {@code fftSize / 2})
	 * @param phase     output phases (length {@code fftSize / 2})
	 */
	public static void unpackMagnitudePhase(float[] fftData, float[] magnitude, float[] phase) {
		phase[0] = (float) Math.PI;
		magnitude[0] = -fftData[0];
		for (int i = 1; i < magnitude.length; i++) {
			final int realIndex = 2 * i;
			final int imgIndex = 2 * i + 1;
			magnitude[i] = (float) Math.sqrt(fftData[realIndex] * fftData[realIndex]
					+ fftData[imgIndex] * fftData[imgIndex]);
			phase[i] = (float) Math.atan2(fftData[imgIndex], fftData[realIndex]);
		}
	}

	/**
	 * The expected phase advance, in radians, of a bin between two adjacent
	 * windows: {@code 2*pi*bin*hop/fftSize}.
	 *
	 * @param bin     the bin index
	 * @param hop     the hop size in samples
	 * @param fftSize the FFT size in samples
	 * @return the expected phase advance in radians
	 */
	public static double expectedAdvance(int bin, int hop, int fftSize) {
		return (double) bin * (2. * Math.PI * (double) hop / (double) fftSize);
	}

	/**
	 * Reduces an angle to the interval {@code [-pi, pi)}.
	 *
	 * <p>
	 * This deliberately mirrors the rounding used by the original Bernsee
	 * implementation so that the legacy pitch shifter stays numerically stable.
	 * </p>
	 *
	 * @param angle the angle in radians
	 * @return the principal value in {@code [-pi, pi)}
	 */
	public static double wrapToPi(double angle) {
		long qpd = (long) (angle / Math.PI);
		if (qpd >= 0) {
			qpd += qpd & 1;
		} else {
			qpd -= qpd & 1;
		}
		return angle - Math.PI * (double) qpd;
	}

	/**
	 * Unwraps an observed phase advance around the expected advance. The
	 * expected advance is extended by the principal deviation so the returned
	 * value is close to the expected advance but can deviate by up to
	 * {@code pi}.
	 *
	 * @param observed the measured phase advance in radians
	 * @param expected the expected phase advance in radians
	 * @return the unwrapped phase advance
	 */
	public static double unwrapAdvance(double observed, double expected) {
		return expected + wrapToPi(observed - expected);
	}

	/**
	 * Adds one windowed synthesis frame to an overlap add accumulator.
	 *
	 * <p>
	 * {@code accumulator[offset + i * stride] += window[i] * frame[i] / divisor}.
	 * The division is kept per element (instead of multiplying with a
	 * precomputed reciprocal) so the original single channel reconstruction is
	 * preserved bit for bit.
	 * </p>
	 *
	 * @param accumulator the overlap add accumulator
	 * @param offset      the first element to update
	 * @param stride      the distance between consecutive accumulator elements
	 * @param frame       the time domain synthesis frame
	 * @param window      the synthesis window
	 * @param divisor     the divisor applied to every element
	 */
	public static void overlapAddScaled(float[] accumulator, int offset, int stride,
			float[] frame, float[] window, float divisor) {
		overlapAddScaled(accumulator, offset, stride, frame, window, 0, frame.length, divisor);
	}

	/**
	 * Adds a sub range of a windowed synthesis frame to an overlap add
	 * accumulator.
	 *
	 * @param accumulator the overlap add accumulator
	 * @param offset      the accumulator element for {@code frame[from]}
	 * @param stride      the distance between consecutive accumulator elements
	 * @param frame       the time domain synthesis frame
	 * @param window      the synthesis window
	 * @param from        the first frame index to add
	 * @param to          the exclusive end frame index to add
	 * @param divisor     the divisor applied to every element
	 */
	public static void overlapAddScaled(float[] accumulator, int offset, int stride,
			float[] frame, float[] window, int from, int to, float divisor) {
		for (int i = from; i < to; i++) {
			accumulator[offset + (i - from) * stride] += window[i] * frame[i] / divisor;
		}
	}

	/**
	 * Adds the squared synthesis window to a per frame normalisation
	 * accumulator. This is what makes the windowed overlap add exact for every
	 * overlap factor, rather than assuming a particular overlap.
	 *
	 * @param normalization the per frame window power accumulator
	 * @param offset        the first element to update
	 * @param stride        the distance between consecutive elements
	 * @param window        the synthesis window
	 */
	public static void accumulateWindowPower(double[] normalization, int offset, int stride,
			float[] window) {
		accumulateWindowPower(normalization, offset, stride, window, 0, window.length);
	}

	/**
	 * Adds a sub range of the squared synthesis window to a normalisation
	 * accumulator.
	 *
	 * @param normalization the per frame window power accumulator
	 * @param offset        the accumulator element for {@code window[from]}
	 * @param stride        the distance between consecutive elements
	 * @param window        the synthesis window
	 * @param from          the first window index to add
	 * @param to            the exclusive end window index to add
	 */
	public static void accumulateWindowPower(double[] normalization, int offset, int stride,
			float[] window, int from, int to) {
		for (int i = from; i < to; i++) {
			normalization[offset + (i - from) * stride] += (double) window[i] * (double) window[i];
		}
	}

	/**
	 * Extracts and normalises one frame from a windowed overlap add
	 * accumulator: {@code output = accumulator / normalization}.
	 *
	 * @param accumulator   the overlap add accumulator
	 * @param accOffset     the first accumulator element
	 * @param accStride     the accumulator stride
	 * @param normalization the per frame window power accumulator
	 * @param normOffset    the first normalisation element
	 * @param normStride    the normalisation stride
	 * @param output        the destination array
	 * @param outOffset     the first destination element
	 * @param outStride     the destination stride
	 * @param length        the number of frames to extract
	 */
	public static void normalizeFrame(float[] accumulator, int accOffset, int accStride,
			double[] normalization, int normOffset, int normStride,
			float[] output, int outOffset, int outStride, int length) {
		for (int i = 0; i < length; i++) {
			final double norm = normalization[normOffset + i * normStride];
			output[outOffset + i * outStride] = (float) (accumulator[accOffset + i * accStride] / norm);
		}
	}
}
