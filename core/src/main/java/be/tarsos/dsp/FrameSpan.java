package be.tarsos.dsp;

/**
 * Absolute source-frame bookkeeping for one audio analysis window.
 *
 * <p>All values are absolute sample frames in the source stream and all
 * intervals are half-open ({@code [from, to)}).</p>
 *
 * @param windowStart the absolute source frame represented by the first
 *                    position of the window's array. It can be before the
 *                    start of a selected range, for example when the first
 *                    window is zero padded.
 * @param validFrom   start of the interval inside the array that contains
 *                    real input (as opposed to zero padding).
 * @param validTo     end of the interval inside the array that contains real
 *                    input.
 * @param newFrom     start of the interval that was newly read from the
 *                    input while producing this window.
 * @param newTo       end of the interval that was newly read from the input
 *                    while producing this window.
 */
public record FrameSpan(long windowStart, long validFrom, long validTo, long newFrom, long newTo) {
}
