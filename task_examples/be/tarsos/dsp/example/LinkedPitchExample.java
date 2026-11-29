package be.tarsos.dsp.example;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Locale;

import be.tarsos.dsp.LinkedPitchShifter;

/**
 * Example that renders a short six channel tone and pitch shifts it with
 * {@link LinkedPitchShifter}, then reports the result.
 *
 * <p>
 * The example is plain Java: it writes a WAV file when given a path, and
 * otherwise only prints a summary. It intentionally keeps the demo signal
 * simple so the per-channel relationships are easy to see.
 * </p>
 */
public final class LinkedPitchExample {

	private static final int SAMPLE_RATE = 48000;
	private static final int CHANNELS = 6;
	private static final int FFT_SIZE = 1024;
	private static final int HOP = 256;

	private LinkedPitchExample() {
	}

	public static void main(String[] args) throws IOException {
		run(args);
	}

	/**
	 * Runs the example. Writes a WAV file when {@code args[0]} is present and
	 * prints a one line summary in every case.
	 *
	 * @param args optional output WAV path
	 * @throws IOException if the WAV file cannot be written
	 */
	public static void run(String[] args) throws IOException {
		int frames = 48000; // one second
		float[] input = new float[frames * CHANNELS];
		double[] frequencies = { 220.0, 277.18, 329.63, 440.0, 554.37, 659.26 };
		for (int t = 0; t < frames; t++) {
			double fade = Math.min(1.0, Math.min(t, frames - 1 - t) / 480.0);
			for (int c = 0; c < CHANNELS; c++) {
				double envelope = 0.15 * fade;
				double phase = c * Math.PI / 6.0;
				input[t * CHANNELS + c] = (float) (envelope * Math.sin(
						2.0 * Math.PI * frequencies[c] * t / SAMPLE_RATE + phase));
			}
		}

		double factor = 1.25;
		LinkedPitchShifter shifter = new LinkedPitchShifter(SAMPLE_RATE, CHANNELS, FFT_SIZE, HOP);
		shifter.setFactorAt(0, factor);
		float[] shifted = render(shifter, input, frames);

		double inputEnergy = energy(input);
		double outputEnergy = energy(shifted);
		System.out.printf(Locale.ROOT,
				"LinkedPitchExample: %d frames, %d channels, factor %.2f, energy %.6f -> %.6f%n",
				frames, CHANNELS, factor, inputEnergy, outputEnergy);
		if (args.length > 0) {
			writeWav(Path.of(args[0]), shifted, frames);
			System.out.println("wrote " + args[0]);
		}
	}

	private static float[] render(LinkedPitchShifter shifter, float[] input, int frames) {
		float[] result = new float[frames * CHANNELS];
		int inputPosition = 0;
		int outputPosition = 0;
		int capacity = 1024;
		boolean eof = false;
		while (!eof || outputPosition < frames) {
			int offered = Math.min(512, frames - inputPosition);
			boolean last = inputPosition + offered >= frames;
			if (last) {
				eof = true;
			}
			float[] chunk = new float[capacity * CHANNELS];
			LinkedPitchShifter.Result r = shifter.process(input, inputPosition * CHANNELS, offered,
					chunk, 0, capacity, last);
			inputPosition += r.consumed;
			for (int i = 0; i < r.produced * CHANNELS; i++) {
				result[outputPosition * CHANNELS + i] = chunk[i];
			}
			outputPosition += r.produced;
			if (r.done && outputPosition >= frames) {
				break;
			}
		}
		return result;
	}

	private static double energy(float[] samples) {
		double total = 0;
		for (float sample : samples) {
			total += (double) sample * sample;
		}
		return total;
	}

	private static void writeWav(Path path, float[] samples, int frames) throws IOException {
		ByteArrayOutputStream bytes = new ByteArrayOutputStream();
		try (DataOutputStream out = new DataOutputStream(bytes)) {
			int dataLength = frames * CHANNELS * 2;
			out.writeBytes("RIFF");
			writeInt(out, 36 + dataLength);
			out.writeBytes("WAVE");
			out.writeBytes("fmt ");
			writeInt(out, 16);
			writeShort(out, 1); // PCM
			writeShort(out, CHANNELS);
			writeInt(out, SAMPLE_RATE);
			writeInt(out, SAMPLE_RATE * CHANNELS * 2);
			writeShort(out, CHANNELS * 2);
			writeShort(out, 16);
			out.writeBytes("data");
			writeInt(out, dataLength);
			for (int i = 0; i < frames * CHANNELS; i++) {
				int value = Math.round(Math.max(-1f, Math.min(1f, samples[i])) * 32767f);
				writeShort(out, value);
			}
		}
		Files.write(path, bytes.toByteArray());
	}

	private static void writeInt(DataOutputStream out, int value) throws IOException {
		out.writeByte(value & 0xff);
		out.writeByte((value >>> 8) & 0xff);
		out.writeByte((value >>> 16) & 0xff);
		out.writeByte((value >>> 24) & 0xff);
	}

	private static void writeShort(DataOutputStream out, int value) throws IOException {
		out.writeByte(value & 0xff);
		out.writeByte((value >>> 8) & 0xff);
	}
}
