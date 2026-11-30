/*
*      _______                       _____   _____ _____
*     |__   __|                     |  __ \ / ____|  __ \
*        | | __ _ _ __ ___  ___  ___| |  | | (___ | |__) |
*        | |/ _` | '__/ __|/ _ \/ __| |  | |\___ \|  ___/
*        | | (_| | |  \__ \ (_) \__ \ |__| |____) | |
*        |_|\__,_|_|  |___/\___/|___/_____/|_____/|_|
*
* -------------------------------------------------------------
*
* TarsosDSP is developed by Joren Six at IPEM, University Ghent
*
* -------------------------------------------------------------
*
*  Info: http://0110.be/tag/TarsosDSP
*  Github: https://github.com/JorenSix/TarsosDSP
*  Releases: http://0110.be/releases/TarsosDSP/
*
*  TarsosDSP includes modified source code by various authors,
*  for credits and info, see README.
*
*/

package be.tarsos.dsp;

/**
 * Describes where the samples in an {@link AudioEvent} come from, in absolute
 * source sample frames.
 * <p>
 * All values are half-open intervals of absolute sample frames:
 * <ul>
 * <li>{@code windowStart} is the absolute source frame that corresponds to the
 * first position of the event's array. It can lie before the start of an
 * explicitly selected range when the first buffer is zero padded.</li>
 * <li>{@code validFrom}/{@code validTo} delimit the frames inside the array
 * that contain real input. Frames outside this interval are zero padding and
 * must not be treated as audio that exists in the selection.</li>
 * <li>{@code newFrom}/{@code newTo} delimit the subset of the valid frames that
 * was read from the input for this event. Overlap frames copied from the
 * previous window are valid but are not new. The interval can be empty
 * ({@code newFrom == newTo}) when a trailing window only contains overlap.</li>
 * </ul>
 * Instances are immutable, so a span that was obtained from an event is never
 * changed by a later window.
 *
 * @param windowStart absolute source frame of the first array position
 * @param validFrom   absolute source frame where the real input starts
 * @param validTo     absolute source frame where the real input ends
 * @param newFrom     absolute source frame where freshly read input starts
 * @param newTo       absolute source frame where freshly read input ends
 */
public record FrameSpan(long windowStart, long validFrom, long validTo, long newFrom, long newTo) {
}
