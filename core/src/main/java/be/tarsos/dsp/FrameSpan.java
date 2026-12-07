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
 * Describes where the contents of one dispatched audio buffer are located in
 * the original stream, in absolute sample frames. All intervals are half-open
 * ({@code [from, to)}).
 *
 * <ul>
 * <li>{@code windowStart} is the absolute source frame that corresponds to the
 * first position of the float array. It can lie before the start of the
 * selected frame range when the first buffer is zero-padded.</li>
 * <li>{@code validFrom}/{@code validTo} delimit the part of the array that
 * holds real input samples. Samples outside this interval are zero padding
 * and were never present in the input.</li>
 * <li>{@code newFrom}/{@code newTo} delimit the frames that were read from the
 * input for this buffer. The interval {@code [validFrom, newFrom)} is overlap
 * carried over from the previous buffer and must not be treated as new
 * content.</li>
 * </ul>
 *
 * Being a record, a previously handed out FrameSpan is never modified by
 * subsequent buffers.
 */
public record FrameSpan(long windowStart, long validFrom, long validTo, long newFrom, long newTo) {
}
