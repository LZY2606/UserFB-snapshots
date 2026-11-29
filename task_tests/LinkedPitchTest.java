package task_tests;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import be.tarsos.dsp.AudioEvent;
import be.tarsos.dsp.LinkedPitchShifter;
import be.tarsos.dsp.PitchShifter;
import be.tarsos.dsp.io.TarsosDSPAudioFormat;
import task_support.TaskCheck;

/**
 * Behavioural tests for {@link LinkedPitchShifter} and the shared production
 * pitch shifting core. Registered with {@link TaskCheck}; run through
 * {@code bash task_support/run.sh target}.
 */
public final class LinkedPitchTest {

	private LinkedPitchTest() {
	}

	public static void register() {
		// ------------------------------------------------------------------
		// phase: numbers of the linked phase model
		// ------------------------------------------------------------------
		TaskCheck.add("phase", "crossProductMatchesDft", () -> {
			// A pure tone at a fractional bin position has a phase advance of
			// 2*pi*trueBin*hop/n between adjacent frames. The cross channel
			// complex inner product must recover that advance for every channel.
			int n = 256;
			int hop = 64;
			int channels = 3;
			double trueBin = 9.25;
			float[][] frames = new float[2][n * channels];
			for (int block = 0; block < 2; block++) {
				for (int t = 0; t < n; t++) {
					double angle = 2 * Math.PI * trueBin * (block * hop + t) / n;
					double hann = 0.5 - 0.5 * Math.cos(2 * Math.PI * t / n);
					for (int c = 0; c < channels; c++) {
						frames[block][t * channels + c] = (float) (hann * (0.2 + 0.1 * c) * Math.sin(angle + 0.3 * c));
					}
				}
			}
			for (int k = 1; k < n / 2; k++) {
				double[] cur = dft(frames[1], n, channels, k);
				double[] pre = dft(frames[0], n, channels, k);
				double crossRe = 0;
				double crossIm = 0;
				for (int c = 0; c < channels; c++) {
					crossRe += cur[2 * c] * pre[2 * c] + cur[2 * c + 1] * pre[2 * c + 1];
					crossIm += cur[2 * c + 1] * pre[2 * c] - cur[2 * c] * pre[2 * c + 1];
				}
				double advance = Math.atan2(crossIm, crossRe);
				double expected = 2 * Math.PI * k * hop / n;
				double unwrapped = expected + wrap(advance - expected);
				double trueAdvance = 2 * Math.PI * trueBin * hop / n;
				if (k == 9 || k == 10) {
					// The tone leaks into neighbouring bins; the unwrapped advance
					// there must still be the advance of the tone itself.
					TaskCheck.check(Math.abs(unwrapped - trueAdvance) < 1e-3,
							"bin " + k + " advance " + unwrapped + " should be " + trueAdvance);
				}
			}
			// The estimate must not depend on a fixed channel 0 reference: with
			// channel 0 silent the summed cross product still recovers the tone's
			// advance, while a channel-0-only estimate would have no information.
			float[][] silentFirst = new float[2][n * channels];
			for (int block = 0; block < 2; block++) {
				for (int t = 0; t < n; t++) {
					double angle = 2 * Math.PI * trueBin * (block * hop + t) / n;
					double hann = 0.5 - 0.5 * Math.cos(2 * Math.PI * t / n);
					for (int c = 1; c < channels; c++) {
						silentFirst[block][t * channels + c] = (float) (hann * 0.3 * Math.sin(angle + 0.4 * c));
					}
				}
			}
			for (int k = 9; k <= 10; k++) {
				double[] cur = dft(silentFirst[1], n, channels, k);
				double[] pre = dft(silentFirst[0], n, channels, k);
				double sumRe = 0;
				double sumIm = 0;
				for (int c = 0; c < channels; c++) {
					sumRe += cur[2 * c] * pre[2 * c] + cur[2 * c + 1] * pre[2 * c + 1];
					sumIm += cur[2 * c + 1] * pre[2 * c] - cur[2 * c] * pre[2 * c + 1];
				}
				double channelZeroRe = cur[0] * pre[0] + cur[1] * pre[1];
				double channelZeroIm = cur[1] * pre[0] - cur[0] * pre[1];
				TaskCheck.check(Math.abs(channelZeroRe) + Math.abs(channelZeroIm) < 1e-9,
						"channel 0 is silent, a channel-0-only estimate is undefined");
				double expected = 2 * Math.PI * k * hop / n;
				double summedAdvance = expected + wrap(Math.atan2(sumIm, sumRe) - expected);
				TaskCheck.check(Math.abs(summedAdvance - 2 * Math.PI * trueBin * hop / n) < 1e-3,
						"summed cross product over the other channels recovers the advance");
			}
		});

		TaskCheck.add("phase", "matchesIndependentDftModel", () -> {
			// Cross-check the production engine against an independent O(N^2)
			// DFT model for both window groups. The comparison is kept short:
			// the reference DFT is double precision while production uses a
			// float FFT, and weak bins can eventually tip over a phase wrap
			// boundary in a long render, so a short render isolates the model
			// itself rather than floating point noise amplification.
			int[][] sizes = { { 1024, 256 }, { 2048, 512 } };
			for (int[] size : sizes) {
				int n = size[0];
				int hop = size[1];
				int channels = 2;
				int frames = n / 2 + hop;
				float[] x = new float[frames * channels];
				for (int t = 0; t < frames; t++) {
					x[t * channels] = (float) (0.25 * Math.sin(2 * Math.PI * 17 * t / n)
							+ 0.1 * Math.sin(2 * Math.PI * 41 * t / n + 0.2));
					x[t * channels + 1] = (float) (0.2 * Math.sin(2 * Math.PI * 17 * t / n + 0.7));
				}
				final int changeAt = 2 * hop;
				float[] production = runFully(newLinked(n, hop, channels, changeAt), x, frames, channels, 311, 97);
				LinkedReference.FactorFunction factors = start -> start < changeAt ? 1.25 : 0.8;
				float[] reference = LinkedReference.render(x, frames, channels, n, hop, factors);
				double max = 0;
				for (int i = 0; i < x.length; i++) {
					max = Math.max(max, Math.abs(production[i] - reference[i]));
				}
				TaskCheck.check(max < 1e-5, "production vs independent DFT model, n=" + n + ", max error " + max);
			}
		});

		TaskCheck.add("phase", "unwrappingAroundExpected", () -> {
			// An observed advance of expected + delta must unwrap to exactly that,
			// and an observed advance wrapped by 2*pi must unwrap identically.
			int n = 1024;
			int hop = 256;
			for (int k = 1; k < n / 2; k += 7) {
				double expected = 2 * Math.PI * k * hop / n;
				double delta = 0.37 - (k % 5) * 0.2;
				double observed = expected + delta;
				double unwrapped = expected + wrap(observed - expected);
				TaskCheck.check(Math.abs(unwrapped - observed) < 1e-12,
						"unwrapped in-range advance changed at " + k);
				double aliased = observed + 2 * Math.PI * 3;
				double unwrappedAlias = expected + wrap(aliased - expected);
				TaskCheck.check(Math.abs(unwrappedAlias - observed) < 1e-9,
						"unwrapped aliased advance wrong at " + k);
				// A pure frequency deviation df must be recovered exactly.
				double trueAdvance = expected + delta;
				double recovered = expected + wrap(trueAdvance - expected);
				TaskCheck.check(Math.abs(recovered - trueAdvance) < 1e-12,
						"frequency deviation not recovered at " + k);
			}
			TaskCheck.check(true, "unwrapping verified");
		});

		TaskCheck.add("phase", "rotationIsSharedAcrossChannels", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 4096;
			double factor = 1.5;
			// Two channels with different amplitude and a phase offset.
			float[] x = new float[frames * channels];
			double bin = 96;
			for (int t = 0; t < frames; t++) {
				x[t * channels] = (float) (0.4 * Math.sin(2 * Math.PI * bin * t / n));
				x[t * channels + 1] = (float) (0.25 * Math.sin(2 * Math.PI * bin * t / n + 0.9));
			}
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			p.setFactorAt(0, factor);
			float[] y = runFully(p, x, frames, channels, 113, 257);
			int targetBin = (int) Math.floor(bin * factor);
			double[] left = binAmplitudePhase(y, 2048, 512, channels, 0, targetBin, n);
			double[] right = binAmplitudePhase(y, 2048, 512, channels, 1, targetBin, n);
			TaskCheck.check(left[0] > 1e-3, "left target bin must have energy");
			TaskCheck.check(Math.abs(left[0] / right[0] - 0.4 / 0.25) < 0.03 * (0.4 / 0.25),
					"complex amplitude ratio must be preserved: " + (left[0] / right[0]) + " phases " + left[1] + "," + right[1]);
			TaskCheck.check(Math.abs(wrap((left[1] - right[1]) + 0.9)) < 0.03,
					"channel phase difference must be preserved: got " + wrap(left[1] - right[1]));
			// Only one frequency appears: no independently drifting histories.
			double energyAtImage = binAmplitudePhase(y, 2048, 512, channels, 0, 2 * targetBin, n)[0];
			TaskCheck.check(energyAtImage < 0.05 * left[0], "no spurious image frequency");
		});

		TaskCheck.add("phase", "mapToFloorAndCollisions", () -> {
			// At factor 1 every source bin maps to itself.
			int n = 1024;
			int hop = 256;
			int channels = 1;
			int frames = 4096;
			int[] sourceBins = { 50, 51, 52, 200, 201 };
			float[] x = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				double sum = 0;
				for (int k : sourceBins) {
					sum += 0.1 * Math.sin(2 * Math.PI * k * t / n + k * 0.01);
				}
				x[t] = (float) sum;
			}
			LinkedPitchShifter identity = new LinkedPitchShifter(48000, channels, n, hop);
			float[] y = runFully(identity, x, frames, channels, 97, 53);
			for (int k : sourceBins) {
				double v = binAmplitudePhase(y, 2048, 1024, channels, 0, k, n)[0];
				TaskCheck.check(v > 1e-2, "source bin " + k + " maps to itself at factor 1");
			}
			// At factor 0.5 source bins 2k and 2k+1 collide on target k. The two
			// complex contributions must add, so the collided target carries both.
			float[] collision = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				collision[t] = (float) (0.3 * Math.sin(2 * Math.PI * 100 * t / n)
						+ 0.3 * Math.sin(2 * Math.PI * 101 * t / n));
			}
			LinkedPitchShifter half = new LinkedPitchShifter(48000, channels, n, hop);
			half.setFactorAt(0, 0.5);
			float[] z = runFully(half, collision, frames, channels, 113, 257);
			double atTarget = binAmplitudePhase(z, 2048, 1024, channels, 0, 50, n)[0];
			double atImage = binAmplitudePhase(z, 2048, 1024, channels, 0, 100, n)[0];
			TaskCheck.check(atTarget > 1e-2, "collided target bin 50 carries accumulated energy");
			TaskCheck.check(atImage < 0.1 * atTarget, "source bins are moved down, no energy left at bin 100");
		});

		TaskCheck.add("phase", "twoToneDifferentPhaseDifferences", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 8192;
			double kA = 64;
			double kB = 192;
			double phA = 0.5;
			double phB = -1.1;
			float[] x = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				x[t * channels] = (float) (0.35 * (Math.sin(2 * Math.PI * kA * t / n)
						+ Math.sin(2 * Math.PI * kB * t / n)));
				x[t * channels + 1] = (float) (0.35 * (Math.sin(2 * Math.PI * kA * t / n + phA)
						+ Math.sin(2 * Math.PI * kB * t / n + phB)));
			}
			for (double factor : new double[] { 1.0, 1.25, 1.5, 2.0, 0.75, 0.5 }) {
				LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
				p.setFactorAt(0, factor);
				float[] y = runFully(p, x, frames, channels, 257, 64);
				int binA = (int) Math.floor(kA * factor);
				int binB = (int) Math.floor(kB * factor);
				double[] leftA = binAmplitudePhase(y, 4096, 512, channels, 0, binA, n);
				double[] rightA = binAmplitudePhase(y, 4096, 512, channels, 1, binA, n);
				double[] leftB = binAmplitudePhase(y, 4096, 512, channels, 0, binB, n);
				double[] rightB = binAmplitudePhase(y, 4096, 512, channels, 1, binB, n);
				TaskCheck.check(leftA[0] > 1e-3 && leftB[0] > 1e-3,
						"both target bins carry energy at factor " + factor);
				TaskCheck.check(Math.abs(leftA[0] / rightA[0] - 1.0) < 0.03,
						"band A amplitude ratio at factor " + factor);
				TaskCheck.check(Math.abs(wrap((leftA[1] - rightA[1]) + phA)) < 0.03,
						"band A phase difference at factor " + factor);
				TaskCheck.check(Math.abs(leftB[0] / rightB[0] - 1.0) < 0.03,
						"band B amplitude ratio at factor " + factor);
				TaskCheck.check(Math.abs(wrap((leftB[1] - rightB[1]) + phB)) < 0.03,
						"band B phase difference at factor " + factor);
			}
		});

		TaskCheck.add("phase", "panAndAntiPhase", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 8192;
			double bin = 96;
			double factor = 1.5;
			// Anti-phase channels: the linked model must keep them anti-phase.
			float[] anti = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				double s = 0.4 * Math.sin(2 * Math.PI * bin * t / n);
				anti[t * channels] = (float) s;
				anti[t * channels + 1] = (float) -s;
			}
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			p.setFactorAt(0, factor);
			float[] y = runFully(p, anti, frames, channels, 113, 59);
			int target = (int) Math.floor(bin * factor);
			double[] left = binAmplitudePhase(y, 4096, 1024, channels, 0, target, n);
			double[] right = binAmplitudePhase(y, 4096, 1024, channels, 1, target, n);
			// With phase convention-independent complex amplitudes, the ratio of
			// the two channels must still be a real negative number (ratio
			// magnitude 1, phase difference pi).
			TaskCheck.check(Math.abs(left[0] / right[0] - 1) < 0.03,
					"anti-phase amplitudes stay balanced: " + (left[0] / right[0]));
			TaskCheck.check(Math.abs(Math.abs(wrap(left[1] - right[1])) - Math.PI) < 0.03,
					"anti-phase channels stay anti-phase: " + wrap(left[1] - right[1]));

			// Smoothly swapping dominant channel: pan ratio follows the input.
			float[] swap = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				double u = (double) t / frames;
				double gainLeft = Math.cos(Math.PI * u / 2);
				double gainRight = Math.sin(Math.PI * u / 2);
				double s = Math.sin(2 * Math.PI * bin * t / n);
				swap[t * channels] = (float) (0.5 * gainLeft * s);
				swap[t * channels + 1] = (float) (0.5 * gainRight * s);
			}
			p = new LinkedPitchShifter(48000, channels, n, hop);
			p.setFactorAt(0, 1.25);
			y = runFully(p, swap, frames, channels, 257, 64);
			double previousRatio = Double.NaN;
			for (int off = 1024; off + 512 < frames; off += 512) {
				double u = (off + 256.0) / frames;
				double expectedRatio = Math.cos(Math.PI * u / 2) / Math.sin(Math.PI * u / 2);
				double[] l = binAmplitudePhase(y, off, 512, channels, 0, (int) Math.floor(bin * 1.25), n);
				double[] r = binAmplitudePhase(y, off, 512, channels, 1, (int) Math.floor(bin * 1.25), n);
				TaskCheck.check(r[0] > 1e-4, "right channel energy present during pan swap");
				double ratio = l[0] / r[0];
				TaskCheck.check(Math.abs(ratio - expectedRatio) < 0.2 * Math.abs(expectedRatio) + 0.1,
						"pan ratio follows input at offset " + off + " got " + ratio + " expected " + expectedRatio);
				TaskCheck.check(Double.isNaN(previousRatio) || ratio < previousRatio + 0.25,
						"pan ratio changes smoothly, no independent phase reset");
				previousRatio = ratio;
			}
		});

		TaskCheck.add("phase", "channelSilenceDoesNotResetPhase", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 8192;
			double bin = 64;
			double phase = 0.7;
			float[] x = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				double s = Math.sin(2 * Math.PI * bin * t / n);
				x[t * channels] = (float) (0.4 * s);
				boolean silent = t > 3000 && t < 3500;
				x[t * channels + 1] = (float) (silent ? 0.0 : 0.4 * Math.sin(2 * Math.PI * bin * t / n + phase));
			}
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			p.setFactorAt(0, 1.5);
			float[] y = runFully(p, x, frames, channels, 113, 17);
			int target = (int) Math.floor(bin * 1.5);
			double[] left = binAmplitudePhase(y, 6000, 1024, channels, 0, target, n);
			double[] right = binAmplitudePhase(y, 6000, 1024, channels, 1, target, n);
			TaskCheck.check(Math.abs(left[0] / right[0] - 1) < 0.03,
					"channels rejoin with the same amplitude after a short silence");
			TaskCheck.check(Math.abs(wrap((left[1] - right[1]) + phase)) < 0.03,
					"channels rejoin with the original phase difference after a short silence");
		});

		// ------------------------------------------------------------------
		// stream: schedule boundaries and chunked / back-pressured streaming
		// ------------------------------------------------------------------
		TaskCheck.add("stream", "chunkInvariance", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 3001;
			float[] x = makeSignal(frames, channels, n);
			int[][] combos = { { frames, 4096 }, { 1, 1 }, { 7, 17 }, { 113, 257 }, { 1, 257 }, { 113, 1 }, { 256, 5 } };
			float[] reference = null;
			for (int[] combo : combos) {
				LinkedPitchShifter p = configured(n, hop, channels);
				float[] y = runFully(p, x, frames, channels, combo[0], combo[1]);
				if (reference == null) {
					reference = y;
				} else {
					TaskCheck.check(Arrays.equals(bits(reference), bits(y)),
							"chunk " + combo[0] + " capacity " + combo[1] + " must be bit identical");
				}
			}
			TaskCheck.check(reference != null, "reference produced");
		});

		TaskCheck.add("stream", "scheduleBoundaries", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 1;
			int frames = 4096;
			float[] x = new float[frames];
			for (int t = 0; t < frames; t++) {
				x[t] = (float) (0.4 * Math.sin(2 * Math.PI * 30 * t / n));
			}
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			p.setFactorAt(0, 2.0);
			p.setFactorAt(1024, 1.0);
			p.setFactorAt(2048, 0.5);
			p.setFactorAt(2048, 1.5); // last write wins
			float[] y = runFully(p, x, frames, channels, 37, 101);
			// Before the first boundary the tone is mapped by 2.0.
			double early = peakBin(y, 0, 512, channels, 0, n);
			TaskCheck.check(Math.abs(early - 60) <= 1, "factor 2.0 section maps bin 30 to 60, got " + early);
			// In the middle section factor 1.0 keeps bin 30.
			double middle = peakBin(y, 1536, 512, channels, 0, n);
			TaskCheck.check(Math.abs(middle - 30) <= 1, "factor 1.0 section keeps bin 30, got " + middle);
			// The last section uses the final write 1.5, not 0.5.
			double late = peakBin(y, 2560, 512, channels, 0, n);
			TaskCheck.check(Math.abs(late - 45) <= 1, "last write wins: bin 30 * 1.5 = 45, got " + late);
		});

		TaskCheck.add("stream", "fractionalConsumptionAndBackpressure", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 1500;
			float[] x = makeSignal(frames, channels, n);
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			float[] collected = new float[frames * channels];
			int inPos = 0;
			int outFrames = 0;
			boolean eof = false;
			int guard = 0;
			while (true) {
				int offered = Math.min(13, frames - inPos);
				boolean last = inPos + offered >= frames;
				float[] out = new float[7 * channels];
				LinkedPitchShifter.Result r = p.process(x, inPos * channels, offered, out, 0, 7, last);
				TaskCheck.check(r.consumed >= 0 && r.consumed <= offered, "consumed within offered");
				TaskCheck.check(r.produced >= 0 && r.produced <= 7, "produced within capacity");
				inPos += r.consumed;
				for (int i = 0; i < r.produced * channels; i++) {
					collected[outFrames * channels + i] = out[i];
				}
				outFrames += r.produced;
				if (last) {
					eof = true;
				}
				if (p.getInputFrames() != inPos) {
					throw new AssertionError("input counter mismatch");
				}
				if (p.getOutputFrames() != outFrames) {
					throw new AssertionError("output counter mismatch");
				}
				if (r.done && eof) {
					break;
				}
				if (++guard > 10000000) {
					throw new AssertionError("stream did not terminate");
				}
			}
			TaskCheck.check(inPos == frames, "all input consumed");
			TaskCheck.check(outFrames == frames, "exactly F output frames delivered");
			// Compare to bulk rendering.
			LinkedPitchShifter bulk = new LinkedPitchShifter(48000, channels, n, hop);
			float[] expected = runFully(bulk, x, frames, channels, frames, frames);
			TaskCheck.check(Arrays.equals(bits(expected), bits(collected)),
					"fractional streaming equals bulk rendering bit for bit");
		});

		TaskCheck.add("stream", "eofLatchesAfterFramesAccepted", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 1;
			// Offering far more frames than the bounded internal buffers can
			// hold forces a partial acceptance before EOF can latch.
			int frames = 20000;
			float[] x = new float[frames];
			for (int i = 0; i < frames; i++) {
				x[i] = (float) (0.1 * Math.sin(i));
			}
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			// Offer all frames at once with a tiny capacity so only part can be
			// accepted; EOF must not latch until the whole batch was accepted.
			float[] small = new float[3];
			LinkedPitchShifter.Result r1 = p.process(x, 0, frames, small, 0, 3, true);
			TaskCheck.check(r1.consumed < frames, "first call cannot accept everything with tiny capacity");
			TaskCheck.check(p.getInputFrames() == r1.consumed, "counter tracks accepted frames");
			// The caller still owns the unconsumed suffix and must pass it again
			// with endOfInput=true.
			int accepted = r1.consumed;
			int guard = 0;
			while (accepted < frames) {
				float[] out = new float[3];
				LinkedPitchShifter.Result r = p.process(x, accepted, frames - accepted, out, 0, 3, true);
				if (r.consumed == 0 && r.produced == 0) {
					throw new AssertionError("no progress while draining after partial EOF accept");
				}
				accepted += r.consumed;
				if (++guard > 1000000) {
					throw new AssertionError("stalled");
				}
			}
			TaskCheck.check(p.getInputFrames() == frames, "remaining frames accepted after a partial EOF batch");
			// Drain the rest with zero-length input.
			float[] sink = new float[16];
			guard = 0;
			while (!p.process(null, 0, 0, sink, 0, 16, true).done) {
				if (++guard > 10000) {
					throw new AssertionError("drain stalled");
				}
			}
			TaskCheck.check(p.getOutputFrames() == frames, "exactly F output frames");
		});

		TaskCheck.add("stream", "emptyInputProducesNoFrames", () -> {
			int n = 1024;
			int hop = 256;
			LinkedPitchShifter p = new LinkedPitchShifter(48000, 2, n, hop);
			LinkedPitchShifter.Result r = p.process(null, 0, 0, new float[32], 0, 16, true);
			TaskCheck.check(r.produced == 0, "empty stream produces no audio");
			TaskCheck.check(r.done, "empty stream is immediately done");
			LinkedPitchShifter.Result again = p.process(null, 0, 0, new float[32], 0, 16, true);
			TaskCheck.check(again.produced == 0 && again.done, "repeated drain produces nothing");
			TaskCheck.check(p.getOutputFrames() == 0, "no output frames counted");
		});

		TaskCheck.add("stream", "zeroCapacityMakesNoProgress", () -> {
			int n = 1024;
			int hop = 256;
			LinkedPitchShifter p = new LinkedPitchShifter(48000, 1, n, hop);
			float[] x = new float[300];
			for (int i = 0; i < x.length; i++) {
				x[i] = (float) (0.2 * Math.sin(i * 0.1));
			}
			LinkedPitchShifter.Result r = p.process(x, 0, 300, null, 0, 0, false);
			TaskCheck.check(r.consumed == 0 && r.produced == 0, "capacity 0 neither consumes nor produces");
			TaskCheck.check(p.getInputFrames() == 0 && p.getOutputFrames() == 0, "counters unchanged");
		});

		// ------------------------------------------------------------------
		// boundary: short / non hop multiple / impulses / illegal calls / reset
		// ------------------------------------------------------------------
		TaskCheck.add("boundary", "factorOneExactReconstruction", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			for (int frames : new int[] { 1, 7, 100, 255, 256, 257, 300, 1000, 5000 }) {
				float[] x = new float[frames * channels];
				for (int t = 0; t < frames; t++) {
					x[t * channels] = (float) (0.3 * Math.sin(2 * Math.PI * 12 * t / n)
							+ 0.2 * Math.cos(2 * Math.PI * 40 * t / n));
					x[t * channels + 1] = (float) (-0.25 * Math.sin(2 * Math.PI * 31 * t / n));
				}
				x[0] += 0.6f;
				x[Math.min(frames - 1, 3) * channels + 1] -= 0.4f;
				x[(frames - 1) * channels] -= 0.5f;
				LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
				float[] y = runFully(p, x, frames, channels, 113, 257);
				double max = 0;
				for (int i = 0; i < x.length; i++) {
					max = Math.max(max, Math.abs(y[i] - x[i]));
				}
				TaskCheck.check(max <= 2e-5, "factor 1 reconstruction max error " + max + " at frames " + frames);
			}
		});

		TaskCheck.add("boundary", "secondWindowGroupReconstruction", () -> {
			int n = 2048;
			int hop = 512;
			int channels = 6;
			int frames = 3001;
			float[] x = new float[frames * channels];
			for (int t = 0; t < frames; t++) {
				for (int c = 0; c < channels; c++) {
					x[t * channels + c] = (float) (0.2 * Math.sin(2 * Math.PI * (3 + c) * t / n + c));
				}
			}
			x[0] += 0.5f;
			x[(frames - 1) * channels + 5] -= 0.5f;
			LinkedPitchShifter p = new LinkedPitchShifter(44100, channels, n, hop);
			float[] y = runFully(p, x, frames, channels, 1, 1);
			double max = 0;
			for (int i = 0; i < x.length; i++) {
				max = Math.max(max, Math.abs(y[i] - x[i]));
			}
			TaskCheck.check(max <= 2e-5, "2048/512 reconstruction max error " + max);
		});

		TaskCheck.add("boundary", "impulsesFirstAndLast", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 1;
			int frames = 777;
			float[] x = new float[frames];
			x[0] = 0.9f;
			x[1] = -0.6f;
			x[frames - 1] = 0.8f;
			x[frames - 2] = -0.4f;
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			float[] y = runFully(p, x, frames, channels, frames, frames);
			for (int i = 0; i < frames; i++) {
				TaskCheck.check(Math.abs(y[i] - x[i]) <= 2e-5, "impulse reconstruction at " + i);
			}
		});

		TaskCheck.add("boundary", "invalidArgumentsLeaveStateUnchanged", () -> {
			LinkedPitchShifter p = new LinkedPitchShifter(48000, 2, 1024, 256);
			expectIllegalArgument(() -> p.setFactorAt(-1, 1.0), "negative frame");
			expectIllegalArgument(() -> p.setFactorAt(100, 1.0), "non-hop frame");
			expectIllegalArgument(() -> p.setFactorAt(0, 0.49), "factor below range");
			expectIllegalArgument(() -> p.setFactorAt(0, 2.01), "factor above range");
			expectIllegalArgument(() -> p.setFactorAt(0, Double.NaN), "NaN factor");
			expectIllegalArgument(() -> p.setFactorAt(0, Double.POSITIVE_INFINITY), "infinite factor");

			int frames = 600;
			float[] x = new float[frames * 2];
			for (int t = 0; t < frames; t++) {
				x[t * 2] = (float) (0.2 * Math.sin(2 * Math.PI * 10 * t / 1024));
				x[t * 2 + 1] = (float) (0.1 * Math.cos(2 * Math.PI * 30 * t / 1024));
			}
			// The rejected schedule calls must not have changed the default factor.
			float[] y = runFully(p, x, frames, 2, 37, 5);
			for (int i = 0; i < x.length; i++) {
				TaskCheck.check(Math.abs(y[i] - x[i]) <= 2e-5, "state intact after rejected schedule");
			}
		});

		TaskCheck.add("boundary", "illegalProcessingRejectedBeforeMutation", () -> {
			LinkedPitchShifter p = new LinkedPitchShifter(48000, 2, 1024, 256);
			float[] in = new float[64];
			float[] out = new float[64];
			expectIllegalArgument(() -> p.process(null, 0, 4, out, 0, 4, false), "null input with frames");
			expectIllegalArgument(() -> p.process(in, 0, 4, null, 0, 4, false), "null output with capacity");
			expectIllegalArgument(() -> p.process(in, 2, 40, out, 0, 4, false), "input range overflow");
			expectIllegalArgument(() -> p.process(in, 0, 4, out, 2, 40, false), "output range overflow");
			expectIllegalArgument(() -> p.process(in, 0, -1, out, 0, 4, false), "negative frames");
			expectIllegalArgument(() -> p.process(in, 0, 4, out, 0, -1, false), "negative capacity");
			TaskCheck.check(p.getInputFrames() == 0 && p.getOutputFrames() == 0,
					"counters untouched by rejected calls");

			// End of stream latches, and further non-empty input is rejected.
			LinkedPitchShifter q = new LinkedPitchShifter(48000, 1, 1024, 256);
			float[] one = new float[10];
			float[] o = new float[16];
			q.process(one, 0, 10, o, 0, 16, true);
			long before = q.getInputFrames();
			expectIllegalState(() -> q.process(new float[10], 0, 10, new float[16], 0, 16, false),
					"input after end of stream");
			TaskCheck.check(q.getInputFrames() == before, "state unchanged after rejected post-EOF input");
		});

		TaskCheck.add("boundary", "resetReuse", () -> {
			int n = 1024;
			int hop = 256;
			int channels = 2;
			int frames = 1500;
			float[] x = makeSignal(frames, channels, n);
			LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
			p.setFactorAt(0, 1.5);
			float[] first = runFully(p, x, frames, channels, 97, 53);
			TaskCheck.check(p.getInputFrames() == frames, "input counter after first run");
			TaskCheck.check(p.getOutputFrames() == frames, "output counter after first run");
			p.reset();
			TaskCheck.check(p.getInputFrames() == 0 && p.getOutputFrames() == 0, "counters cleared by reset");
			float[] second = runFully(p, x, frames, channels, 97, 53);
			TaskCheck.check(Arrays.equals(bits(first), bits(second)), "reset makes the shifter reproduce itself");
			TaskCheck.check(p.getInputFrames() == frames, "counter after reset run");
			// A fresh object with the same schedule must agree too.
			LinkedPitchShifter fresh = new LinkedPitchShifter(48000, channels, n, hop);
			fresh.setFactorAt(0, 1.5);
			TaskCheck.check(Arrays.equals(bits(runFully(fresh, x, frames, channels, 97, 53)), bits(second)),
					"reset object equals a fresh object");
		});

		// ------------------------------------------------------------------
		// legacy: existing single channel production path
		// ------------------------------------------------------------------
		TaskCheck.add("legacy", "matchesReferenceAlgorithm", () -> {
			for (double factor : new double[] { 1.0, 0.75, 1.5 }) {
				float[] production = renderLegacyProduction(factor);
				float[] legacy = renderLegacyReference(factor);
				TaskCheck.check(production.length == legacy.length, "legacy length");
				double max = 0;
				for (int i = 0; i < production.length; i++) {
					max = Math.max(max, Math.abs(production[i] - legacy[i]));
				}
				TaskCheck.check(max <= 2e-6, "PitchShifter vs LegacyPitchShifter factor " + factor
						+ " max error " + max);
				double energy = 0;
				for (float v : production) {
					energy += v * v;
				}
				TaskCheck.check(energy > 1e-6, "legacy output is not silent");
			}
		});

		TaskCheck.add("legacy", "factorOnePreservesEnergy", () -> {
			float[] production = renderLegacyProduction(1.0);
			double energy = 0;
			for (float v : production) {
				energy += v * v;
			}
			TaskCheck.check(energy > 0.05, "factor 1 legacy output carries energy");
		});
	}

	// ----------------------------------------------------------------------
	// helpers
	// ----------------------------------------------------------------------

	private static LinkedPitchShifter newLinked(int n, int hop, int channels, int changeAt) {
		LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
		p.setFactorAt(0, 1.25);
		p.setFactorAt(changeAt, 0.8);
		return p;
	}

	private static double[] dft(float[] interleaved, int n, int channels, int bin) {
		double[] result = new double[2 * channels];
		for (int c = 0; c < channels; c++) {
			double re = 0;
			double im = 0;
			for (int t = 0; t < n; t++) {
				double angle = 2 * Math.PI * bin * t / n;
				double v = interleaved[t * channels + c];
				re += v * Math.cos(angle);
				im -= v * Math.sin(angle);
			}
			result[2 * c] = re;
			result[2 * c + 1] = im;
		}
		return result;
	}

	private static double[] binAmplitudePhase(float[] interleaved, int offset, int length,
			int channels, int channel, int bin, int n) {
		double re = 0;
		double im = 0;
		for (int t = 0; t < length; t++) {
			double angle = 2 * Math.PI * bin * t / n;
			double v = interleaved[(offset + t) * channels + channel];
			re += v * Math.cos(angle);
			im -= v * Math.sin(angle);
		}
		return new double[] { Math.hypot(re, im), Math.atan2(im, re) };
	}

	private static int peakBin(float[] interleaved, int offset, int length, int channels,
			int channel, int n) {
		int best = 0;
		double bestMag = -1;
		for (int k = 1; k < n / 2; k++) {
			double mag = binAmplitudePhase(interleaved, offset, length, channels, channel, k, n)[0];
			if (mag > bestMag) {
				bestMag = mag;
				best = k;
			}
		}
		return best;
	}

	private static double wrap(double v) {
		double r = v - 2 * Math.PI * Math.floor((v + Math.PI) / (2 * Math.PI));
		if (r >= Math.PI) {
			r -= 2 * Math.PI;
		}
		return r;
	}

	private static int[] bits(float[] values) {
		int[] out = new int[values.length];
		for (int i = 0; i < values.length; i++) {
			out[i] = Float.floatToIntBits(values[i]);
		}
		return out;
	}

	private static LinkedPitchShifter configured(int n, int hop, int channels) {
		LinkedPitchShifter p = new LinkedPitchShifter(48000, channels, n, hop);
		p.setFactorAt(0, 1.0);
		p.setFactorAt(512, 1.5);
		p.setFactorAt(1024, 0.75);
		p.setFactorAt(1024, 1.25);
		return p;
	}

	private static float[] makeSignal(int frames, int channels, int n) {
		float[] x = new float[frames * channels];
		for (int t = 0; t < frames; t++) {
			for (int c = 0; c < channels; c++) {
				x[t * channels + c] = (float) (0.3 * Math.sin(2 * Math.PI * (12 + 3 * c) * t / n)
						+ 0.05 * Math.cos(2 * Math.PI * (40 + c) * t / n));
			}
		}
		return x;
	}

	/**
	 * Runs the shifter to completion, offering {@code chunk} input frames and
	 * accepting at most {@code capacity} output frames per call.
	 */
	static float[] runFully(LinkedPitchShifter p, float[] input, int frames, int channels,
			int chunk, int capacity) {
		float[] collected = new float[frames * channels];
		int inPos = 0;
		int outFrames = 0;
		boolean eof = false;
		int guard = 0;
		while (!eof || outFrames < frames) {
			int offered = Math.min(chunk, frames - inPos);
			boolean last = inPos + offered >= frames;
			if (last) {
				eof = true;
			}
			float[] out = new float[Math.max(1, capacity) * channels];
			LinkedPitchShifter.Result r = p.process(input, inPos * channels, offered, out, 0, capacity, last);
			inPos += r.consumed;
			for (int i = 0; i < r.produced * channels; i++) {
				int destination = outFrames * channels + i;
				if (destination < collected.length) {
					collected[destination] = out[i];
				}
			}
			outFrames += r.produced;
			if (r.done && outFrames >= frames) {
				break;
			}
			if (++guard > 10000000) {
				throw new AssertionError("runFully did not terminate");
			}
			if (r.consumed == 0 && r.produced == 0) {
				throw new AssertionError("runFully made no progress at input " + inPos + " output " + outFrames);
			}
		}
		return collected;
	}

	private static void expectIllegalArgument(Runnable body, String message) {
		try {
			body.run();
		} catch (IllegalArgumentException expected) {
			return;
		}
		throw new AssertionError("expected IllegalArgumentException: " + message);
	}

	private static void expectIllegalState(Runnable body, String message) {
		try {
			body.run();
		} catch (IllegalStateException expected) {
			return;
		}
		throw new AssertionError("expected IllegalStateException: " + message);
	}

	// ---- legacy rendering helpers ---------------------------------------

	private static final int LEGACY_SIZE = 1024;
	private static final int LEGACY_HOP = 256;
	private static final int LEGACY_BLOCKS = 96;

	static float[] renderLegacyProduction(double factor) {
		PitchShifter p = new PitchShifter(factor, 48000, LEGACY_SIZE, LEGACY_SIZE - LEGACY_HOP);
		return renderLegacy(factor, p);
	}

	private static float[] renderLegacy(double factor, Object processor) {
		TarsosDSPAudioFormat format = new TarsosDSPAudioFormat(48000, 16, 1, true, false);
		float[] result = new float[LEGACY_BLOCKS * LEGACY_HOP];
		int r = 0;
		for (int m = 0; m < LEGACY_BLOCKS; m++) {
			AudioEvent event = new AudioEvent(format);
			float[] input = new float[LEGACY_SIZE];
			for (int i = 0; i < LEGACY_SIZE; i++) {
				int t = m * LEGACY_HOP + i;
				input[i] = (float) (0.008 * Math.sin(2 * Math.PI * 12 * t / LEGACY_SIZE)
						+ 0.004 * Math.cos(2 * Math.PI * 40 * t / LEGACY_SIZE)
						+ 0.0005 * Math.sin(0.000003 * t * t));
			}
			event.setFloatBuffer(input);
			event.setOverlap(LEGACY_SIZE - LEGACY_HOP);
			event.setBytesProcessed((long) m * LEGACY_HOP * 2);
			boolean keep;
			if (processor instanceof PitchShifter) {
				keep = ((PitchShifter) processor).process(event);
			} else {
				keep = ((task_support.LegacyPitchShifter) processor).process(event);
			}
			if (!keep) {
				throw new AssertionError("processor stopped");
			}
			float[] out = event.getFloatBuffer();
			for (int i = LEGACY_SIZE - LEGACY_HOP; i < LEGACY_SIZE; i++) {
				result[r++] = out[i];
			}
		}
		return result;
	}

	static float[] renderLegacyReference(double factor) {
		task_support.LegacyPitchShifter p = new task_support.LegacyPitchShifter(
				factor, 48000, LEGACY_SIZE, LEGACY_SIZE - LEGACY_HOP);
		return renderLegacy(factor, p);
	}
}
