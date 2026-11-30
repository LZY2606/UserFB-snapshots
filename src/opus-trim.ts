import { ArrayBufferTarget } from './target';

/**
 * Helpers for muxing Opus audio with explicit gapless trimming (pre-skip / encoder delay and end-of-stream
 * discard padding). Everything here works purely on container bookkeeping and the already-encoded Opus
 * packets - no resampling or re-encoding is ever performed.
 *
 * Only a non-streaming {@link ArrayBufferTarget}, the `A_OPUS` codec ID and a 48 kHz sample rate are
 * supported in this mode.
 */

/** Options for enabling Opus gapless trimming on an audio track. */
export interface OpusTrimOptions {
	/** Number of samples that the decoder must skip at the start of the stream (the OpusHead pre-skip). */
	preSkipSamples: number
}

/** Per-packet timing information required while trimming. */
export interface OpusChunkTiming {
	/** Amount of samples decoded from this packet, including any padding. */
	decodedSamples: number,
	/**
	 * Samples of padding to discard at the end of this packet. Only allowed on the final packet of the track,
	 * where a positive value signals that no more audio follows. Defaults to 0 when omitted.
	 */
	discardPaddingSamples?: number
}

/** Fixed SeekPreRoll mandated by the Matroska/WebM Opus mapping: 80 ms. */
export const OPUS_SEEK_PREROLL_NS = 80_000_000;
/** Sample rate required by the Opus mapping in WebM. */
export const OPUS_SAMPLE_RATE = 48_000;

const OPUS_HEAD_MAGIC = [0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64]; // "OpusHead"
const OPUS_HEAD_MIN_SIZE = 19;

/**
 * Parses an Opus identification header ("OpusHead") out of a decoder configuration description and returns
 * the declared pre-skip in samples. Throws if the buffer does not contain a valid OpusHead.
 */
export const parseOpusHeadPreSkip = (description: AllowSharedBufferSource): number => {
	let bytes: Uint8Array;
	if (description instanceof Uint8Array) {
		bytes = description;
	} else if (description instanceof ArrayBuffer) {
		bytes = new Uint8Array(description);
	} else {
		// Other BufferSource views (e.g. a DataView or a different typed array).
		bytes = new Uint8Array(description.buffer as ArrayBuffer, description.byteOffset, description.byteLength);
	}

	if (bytes.byteLength < OPUS_HEAD_MIN_SIZE) {
		throw new Error(
			`Invalid OpusHead: must be at least ${OPUS_HEAD_MIN_SIZE} bytes long (got ${bytes.byteLength}).`
		);
	}

	for (let i = 0; i < OPUS_HEAD_MAGIC.length; i++) {
		if (bytes[i] !== OPUS_HEAD_MAGIC[i]) {
			throw new Error('Invalid OpusHead: missing the "OpusHead" magic signature.');
		}
	}

	// The Opus identification header is version 1 and defines no header flags.
	if (bytes[8] !== 1) {
		throw new Error(`Invalid OpusHead: unsupported version ${bytes[8]}, only version 1 is supported.`);
	}

	let channelCount = bytes[9];
	if (channelCount < 1 || channelCount > 255) {
		throw new Error(`Invalid OpusHead: invalid channel count ${channelCount}.`);
	}

	// Pre-skip is a 16-bit unsigned little-endian integer at offset 10. Coerce to uint32 so values with the
	// top bit set are not interpreted as negative.
	return (bytes[10] | (bytes[11] << 8)) >>> 0;
};

/**
 * Validates the trimming configuration against the muxer options. Throws if the current configuration does
 * not support Opus trimming.
 */
export const validateOpusTrimConfiguration = (options: {
	target: unknown,
	streaming?: boolean,
	audio?: { codec: string, sampleRate: number }
}): void => {
	if (options.streaming) {
		throw new Error('Opus trimming (opusTrim) is only supported for non-streaming muxers.');
	}

	if (!(options.target instanceof ArrayBufferTarget)) {
		throw new Error('Opus trimming (opusTrim) is only supported with an ArrayBufferTarget.');
	}

	if (options.audio.codec !== 'A_OPUS') {
		throw new Error(
			`Opus trimming (opusTrim) is only supported for the A_OPUS codec (got ${options.audio.codec}).`
		);
	}

	if (options.audio.sampleRate !== OPUS_SAMPLE_RATE) {
		throw new Error(
			`Opus trimming (opusTrim) requires a sample rate of ${OPUS_SAMPLE_RATE} Hz ` +
			`(got ${options.audio.sampleRate} Hz).`
		);
	}
};

/**
 * Converts a duration in Opus samples (at 48 kHz) to nanoseconds, rounding to the nearest whole nanosecond.
 * The value is never rounded to whole milliseconds, since sample-accurate trimming requires nanosecond
 * precision.
 */
export const opusSamplesToNanoseconds = (samples: number): number => {
	if (!Number.isInteger(samples) || samples < 0) {
		throw new Error(`Invalid Opus sample count: ${samples}. Must be a non-negative integer.`);
	}

	// Round to the nearest integer nanosecond rather than truncating, so the container timeline stays as close
	// as possible to the true sample-accurate presentation times.
	return Math.round((samples * 1_000_000_000) / OPUS_SAMPLE_RATE);
};

/**
 * Validates the per-packet timing of a trimmed audio chunk.
 * @param timing The timing passed alongside the raw packet.
 * @param sawFinalPacket Whether a packet carrying a positive discard padding has already been written.
 * @returns The normalized timing, with discard padding defaulted to 0.
 */
export const validateOpusChunkTiming = (
	timing: OpusChunkTiming | undefined,
	sawFinalPacket: boolean
): { decodedSamples: number, discardPaddingSamples: number } => {
	if (!timing || typeof timing !== 'object') {
		throw new Error(
			'Opus trimming is enabled: addAudioChunkRaw requires a fifth "timing" argument with ' +
			'timing.decodedSamples for every audio packet.'
		);
	}

	let { decodedSamples, discardPaddingSamples = 0 } = timing;

	if (!Number.isInteger(decodedSamples) || decodedSamples <= 0) {
		throw new Error(`Invalid timing.decodedSamples: ${decodedSamples}. Must be a positive integer.`);
	}

	if (!Number.isInteger(discardPaddingSamples) || discardPaddingSamples < 0) {
		throw new Error(
			`Invalid timing.discardPaddingSamples: ${discardPaddingSamples}. Must be a non-negative integer.`
		);
	}

	// A non-zero discard must leave at least one presented sample in the packet.
	if (discardPaddingSamples !== 0 && discardPaddingSamples >= decodedSamples) {
		throw new Error(
			`Invalid timing.discardPaddingSamples: ${discardPaddingSamples} must be smaller than ` +
			`timing.decodedSamples (${decodedSamples}).`
		);
	}

	if (sawFinalPacket) {
		throw new Error(
			'Cannot add more audio packets after a packet carrying a positive discardPaddingSamples: that ' +
			'packet was declared to be the final packet of the track.'
		);
	}

	return { decodedSamples, discardPaddingSamples };
};
