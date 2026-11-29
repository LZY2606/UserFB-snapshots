package task_tests;

/**
 * A deliberately small, independent reference implementation of the linked
 * phase vocoder's analysis/reconstruction steps.
 *
 * <p>
 * This model is written from the specification and from complex arithmetic
 * primitives only (an explicit O(N^2) DFT, not the production FFT) so that the
 * linked pitch shifter tests can verify the production code against a second,
 * independent implementation of the same mathematics.
 * </p>
 */
final class LinkedReference {

	interface FactorFunction {
		double factorAt(long windowStart);
	}

	private LinkedReference() {
	}

	static double[] hann(int n) {
		double[] w = new double[n];
		for (int i = 0; i < n; i++) {
			w[i] = 0.5 - 0.5 * Math.cos(2.0 * Math.PI * i / n);
		}
		return w;
	}

	/** Complex DFT bin k of a real signal window with explicit cos/sin sums. */
	static double[] dftBin(double[] windowed, double bin, int n) {
		double re = 0.0;
		double im = 0.0;
		for (int t = 0; t < n; t++) {
			double angle = 2.0 * Math.PI * bin * t / n;
			re += windowed[t] * Math.cos(angle);
			im -= windowed[t] * Math.sin(angle);
		}
		return new double[] { re, im };
	}

	private static double wrapToPi(double v) {
		double r = v - 2.0 * Math.PI * Math.floor((v + Math.PI) / (2.0 * Math.PI));
		if (r >= Math.PI) {
			r -= 2.0 * Math.PI;
		}
		return r;
	}

	/**
	 * Renders mono/poly interleaved audio through the reference model.
	 */
	static float[] render(float[] input, int frames, int channels, int n, int hop, FactorFunction factors) {
		double[] w = hann(n);
		double[] out = new double[frames * channels];
		double[] norm = new double[frames];
		double[][] ola = new double[channels][frames];

		double[] rotation = new double[n / 2 + 1];
		double[][] prevRe = new double[channels][n / 2 + 1];
		double[][] prevIm = new double[channels][n / 2 + 1];
		boolean hasPrev = false;

		int first = -(n / hop - 1);
		int last = frames == 0 ? -1 : (frames - 1) / hop;

		for (int m = first; m <= last; m++) {
			long start = (long) m * hop;
			double factor = factors.factorAt(start);

			double[][] re = new double[channels][n / 2 + 1];
			double[][] im = new double[channels][n / 2 + 1];
			for (int c = 0; c < channels; c++) {
				double[] framed = new double[n];
				for (int t = 0; t < n; t++) {
					long a = start + t;
					double v = (a >= 0 && a < frames) ? input[(int) a * channels + c] : 0.0;
					framed[t] = v * w[t];
				}
				for (int k = 0; k <= n / 2; k++) {
					double[] bin = dftBin(framed, k, n);
					re[c][k] = bin[0];
					im[c][k] = bin[1];
				}
			}

			for (int k = 0; k <= n / 2; k++) {
				if (!hasPrev || k == 0 || k == n / 2) {
					rotation[k] = 0.0;
					continue;
				}
				double expected = 2.0 * Math.PI * k * hop / n;
				double crossRe = 0.0;
				double crossIm = 0.0;
				for (int c = 0; c < channels; c++) {
					crossRe += re[c][k] * prevRe[c][k] + im[c][k] * prevIm[c][k];
					crossIm += im[c][k] * prevRe[c][k] - re[c][k] * prevIm[c][k];
				}
				double advance = expected;
				if (crossRe != 0.0 || crossIm != 0.0) {
					double observed = Math.atan2(crossIm, crossRe);
					advance = expected + wrapToPi(observed - expected);
				}
				rotation[k] = wrapToPi(rotation[k] + (factor - 1.0) * advance);
			}

			double[][] tre = new double[channels][n / 2 + 1];
			double[][] tim = new double[channels][n / 2 + 1];
			for (int k = 0; k <= n / 2; k++) {
				int target = (int) Math.floor(k * factor);
				if (target > n / 2) {
					continue;
				}
				double cos = Math.cos(rotation[k]);
				double sin = Math.sin(rotation[k]);
				for (int c = 0; c < channels; c++) {
					tre[c][target] += re[c][k] * cos - im[c][k] * sin;
					tim[c][target] += re[c][k] * sin + im[c][k] * cos;
				}
			}

			for (int c = 0; c < channels; c++) {
				for (int sample = 0; sample < n; sample++) {
					long a = start + sample;
					if (a < 0 || a >= frames) {
						continue;
					}
					double value = 0.0;
					for (int k = 0; k <= n / 2; k++) {
						double angle = 2.0 * Math.PI * k * sample / n;
						double c1 = tre[c][k];
						double s1 = tim[c][k];
						double realPart;
						if (k == 0 || k == n / 2) {
							realPart = c1 * Math.cos(angle);
						} else {
							realPart = c1 * Math.cos(angle) - s1 * Math.sin(angle);
						}
						double scale = (k == 0 || k == n / 2) ? 1.0 : 2.0;
						value += scale * realPart;
					}
					value /= n;
					ola[c][(int) a] += w[sample] * value;
				}
				for (int sample = 0; sample < n; sample++) {
					long a = start + sample;
					if (a < 0 || a >= frames) {
						continue;
					}
					if (c == 0) {
						norm[(int) a] += w[sample] * w[sample];
					}
				}
			}

			for (int c = 0; c < channels; c++) {
				System.arraycopy(re[c], 0, prevRe[c], 0, n / 2 + 1);
				System.arraycopy(im[c], 0, prevIm[c], 0, n / 2 + 1);
			}
			hasPrev = true;
		}

		float[] result = new float[frames * channels];
		for (int t = 0; t < frames; t++) {
			for (int c = 0; c < channels; c++) {
				result[t * channels + c] = (float) (ola[c][t] / norm[t]);
			}
		}
		return result;
	}

	/**
	 * Builds a fixed interleaved tone with per-channel amplitude and phase, used
	 * to check the panning / phase relationship preservation.
	 */
	static float[] tone(int frames, int channels, int n, double bin, double[] amplitudes, double[] phases) {
		float[] x = new float[frames * channels];
		for (int t = 0; t < frames; t++) {
			double base = 2.0 * Math.PI * bin * t / n;
			for (int c = 0; c < channels; c++) {
				x[t * channels + c] = (float) (amplitudes[c] * Math.sin(base + phases[c]));
			}
		}
		return x;
	}
}
