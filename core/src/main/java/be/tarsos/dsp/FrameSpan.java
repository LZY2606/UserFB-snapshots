package be.tarsos.dsp;

/**
 * Describes how the samples in an {@link AudioEvent} buffer relate to the
 * absolute sample frames of the audio source.
 *
 * <p>All values are expressed in absolute sample frames (not bytes and not
 * seconds) and the intervals are half open.</p>
 *
 * <ul>
 *   <li>{@code windowStart}: absolute source frame that corresponds to the
 *       first position of the buffer. It can be before the start of the
 *       selected range, for example when the first window is zero padded.</li>
 *   <li>{@code validFrom}, {@code validTo}: the part of the buffer that
 *       contains real input, excluding zero padding and excluding samples
 *       outside the selection.</li>
 *   <li>{@code newFrom}, {@code newTo}: the part of the buffer that was read
 *       from the input for this window. It is contained in the valid interval
 *       and identifies the samples that were not already present in the
 *       previous, overlapping window.</li>
 * </ul>
 *
 * Instances are immutable, so a span handed to an {@link AudioProcessor}
 * stays valid and is not changed when later windows are produced.
 */
public record FrameSpan(long windowStart, long validFrom, long validTo, long newFrom, long newTo) {
}
