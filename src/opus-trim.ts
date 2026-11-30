/**
 * Helpers for container-level Opus trimming (pre-skip and end padding). No audio data is ever resampled or re-encoded:
 * the compressed packets are kept as-is, and only EBML timing metadata is written around them.
 */

export interface OpusTrimOptions {
	/** Number of samples the encoder inserted at the start of the stream (the OpusHead `pre-skip` field). */
	preSkipSamples: number
}

/** Timing information that must accompany every raw audio chunk while Opus trimming is enabled. */
export interface AudioChunkTiming {
	/** Number of decoded samples contained in the chunk. */
	decodedSamples: number,
	/** Samples of padding at the end of the chunk; only permitted on the final chunk of the track. */
	discardPaddingSamples?: number
}

/** Opus in WebM is always clocked at 48 kHz. */
export const OPUS_SAMPLE_RATE = 48000;
/** Matroska mandates a fixed 80 ms seek pre-roll for Opus tracks. */
export const OPUS_SEEK_PREROLL_NS = 80 * 10**6;

const OPUS_HEAD_MAGIC = [0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64]; // "OpusHead"
const OPUS_HEAD_MIN_SIZE = 19;
const OPUS_HEAD_VERSION_OFFSET = 8;
const OPUS_HEAD_PRE_SKIP_OFFSET = 10;

/**
 * Converts a sample count to nanoseconds, rounding to the nearest whole nanosecond. Conversion to whole milliseconds
 * is intentionally not offered: sub-millisecond sample counts (e.g. 188 samples at 48 kHz) must not be rounded away.
 */
export const samplesToNanoseconds = (samples: number, sampleRate: number) => {
	return Math.round((samples * 10**9) / sampleRate);
};

/** Validates the `opusTrim` option and the muxer configuration it requires. */
export function assertOpusTrimSupported(args: {
	isArrayBufferTarget: boolean,
	streaming: boolean,
	codec: string,
	sampleRate: number,
	trim: OpusTrimOptions
}) {
	let trim = args.trim;
	if (typeof trim !== 'object' || trim === null) {
		throw new TypeError('audio.opusTrim, when provided, must be an object.');
	}
	if (!Number.isInteger(trim.preSkipSamples) || trim.preSkipSamples < 0 || trim.preSkipSamples > 0xffff) {
		throw new TypeError(
			`Invalid opusTrim.preSkipSamples: ${trim.preSkipSamples}. Must be an integer between 0 and 65535.`
		);
	}
	if (!args.isArrayBufferTarget) {
		throw new Error('Opus trimming is only supported with a non-streaming ArrayBufferTarget.');
	}
	if (args.streaming) {
		throw new Error('Opus trimming is not supported in streaming mode.');
	}
	if (args.codec !== 'A_OPUS') {
		throw new Error(`Opus trimming requires the 'A_OPUS' codec (received '${args.codec}').`);
	}
	if (args.sampleRate !== OPUS_SAMPLE_RATE) {
		throw new Error(`Opus trimming requires a sample rate of ${OPUS_SAMPLE_RATE} Hz (received ${args.sampleRate}).`);
	}
}

function toUint8Array(description: AllowSharedBufferSource): Uint8Array {
	if (description instanceof ArrayBuffer) return new Uint8Array(description);
	return new Uint8Array(description.buffer, description.byteOffset, description.byteLength);
}

/**
 * Parses the pre-skip sample count out of an OpusHead packet (the audio track's CodecPrivate), throwing if the data
 * does not look like a legal OpusHead.
 */
export function readOpusHeadPreSkip(description: AllowSharedBufferSource): number {
	let bytes = toUint8Array(description);

	if (bytes.byteLength < OPUS_HEAD_MIN_SIZE) {
		throw new Error(
			`Invalid OpusHead: needs at least ${OPUS_HEAD_MIN_SIZE} bytes, received ${bytes.byteLength}.`
		);
	}
	for (let i = 0; i < OPUS_HEAD_MAGIC.length; i++) {
		if (bytes[i] !== OPUS_HEAD_MAGIC[i]) {
			throw new Error('Invalid OpusHead: missing the "OpusHead" identification signature.');
		}
	}
	if (bytes[OPUS_HEAD_VERSION_OFFSET] !== 1) {
		throw new Error(`Invalid OpusHead: unsupported version ${bytes[OPUS_HEAD_VERSION_OFFSET]}, expected 1.`);
	}

	return bytes[OPUS_HEAD_PRE_SKIP_OFFSET] | (bytes[OPUS_HEAD_PRE_SKIP_OFFSET + 1] << 8);
}

/** Validates the per-chunk timing object, returning normalized values (missing padding defaults to zero). */
export function validateAudioChunkTiming(timing: AudioChunkTiming): {
	decodedSamples: number,
	discardPaddingSamples: number
} {
	if (typeof timing !== 'object' || timing === null) {
		throw new TypeError(
			'Opus trimming requires timing information: pass an object with `decodedSamples` as the fifth argument ' +
			'to addAudioChunkRaw.'
		);
	}
	if (!Number.isInteger(timing.decodedSamples) || timing.decodedSamples <= 0) {
		throw new TypeError(
			`Invalid timing.decodedSamples: ${timing.decodedSamples}. Must be a positive integer.`
		);
	}

	let discardPaddingSamples = timing.discardPaddingSamples ?? 0;
	if (!Number.isInteger(discardPaddingSamples) || discardPaddingSamples < 0) {
		throw new TypeError(
			`Invalid timing.discardPaddingSamples: ${timing.discardPaddingSamples}. Must be a non-negative integer.`
		);
	}
	if (discardPaddingSamples >= timing.decodedSamples) {
		throw new Error(
			`timing.discardPaddingSamples (${discardPaddingSamples}) must be smaller than timing.decodedSamples ` +
			`(${timing.decodedSamples}).`
		);
	}

	return { decodedSamples: timing.decodedSamples, discardPaddingSamples };
}
