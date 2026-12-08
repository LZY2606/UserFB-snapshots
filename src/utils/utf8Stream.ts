/**
 * A strict UTF-8 decoder that is safe to feed byte spans which cut through the
 * middle of a multi-byte sequence.
 *
 * The tokenizer's byte loop works one chunk at a time and a TCP chunk (or a
 * test harness) can end after any single byte, including the lead or a
 * continuation byte of a 2–4 byte character. A decoder called once per span
 * with `stream: false` would either throw on a harmless split or (when the
 * tokenizer tried to reassemble the sequence itself) feed a half-built buffer
 * to the decoder and silently produce replacement characters / NUL bytes.
 *
 * This wrapper keeps the decoder in streaming mode: complete sequences are
 * returned as JavaScript text as soon as they are whole, while a trailing
 * partial sequence is carried into the next {@linkcode decodeSpan} call, no
 * matter how many chunks its remaining bytes are spread over. `TextDecoder`
 * is constructed with `fatal: true`, so every malformed sequence -- a
 * truncated sequence at end of input, an orphan continuation byte, an
 * overlong encoding (`C0`/`C1`, `E0 80`, `F0 80`, ...), a UTF-16 surrogate
 * encoded as UTF-8 (`ED A0 .. ED BF`), or a code point above U+10FFFF --
 * makes the decode throw instead of being replaced by U+FFFD.
 *
 * @module
 */

/**
 * Incremental, validating UTF-8 decoder for the bytes of one JSON string
 * token at a time.
 */
export class StrictUtf8Decoder {
  private decoder: TextDecoder;

  public constructor() {
    this.decoder = new TextDecoder("utf-8", { fatal: true });
  }

  /**
   * Decodes the bytes in `buf[start..end)` as part of an ongoing string.
   *
   * Any complete UTF-8 sequence in the span is returned as decoded text; a
   * sequence that ends inside the span but is not yet complete is buffered
   * inside the decoder and completed by a later call. Throws a `TypeError`
   * (the fatal decoder's error) on malformed bytes.
   */
  public decodeSpan(buf: Uint8Array, start: number, end: number): string {
    return this.decoder.decode(buf.subarray(start, end), { stream: true });
  }

  /**
   * Declares that the string's bytes are complete and flushes the decoder.
   *
   * Returns any trailing decoded text (normally empty, since streaming calls
   * already emit complete sequences). Throws if the stream ends in the middle
   * of a multi-byte sequence or another invalid sequence was buffered. The
   * non-streaming flush also resets the underlying decoder, so a clean finish
   * leaves this instance ready for the next string.
   */
  public finish(): string {
    return this.decoder.decode(new Uint8Array(0));
  }

  /** Discards all carried state and starts a fresh decode session. */
  public reset(): void {
    this.decoder = new TextDecoder("utf-8", { fatal: true });
  }
}
