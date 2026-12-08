/**
 * The accumulators that the tokenizer gathers strings and numbers into while
 * their bytes arrive.
 *
 * @module
 */

/**
 * An accumulator of token content that can be turned into a string.
 *
 * The tokenizer uses one of these per string and number token, since a value
 * can be split across any number of `write()` calls.
 */
export interface StringBuilder {
  /** How many source bytes have been appended since the last {@linkcode StringBuilder.reset}. */
  byteLength: number;
  /** Appends a single-byte (ASCII) character or a decoded code unit. */
  appendChar: (char: number) => void;
  /** Appends the utf-8 bytes in `buf` between `start` and `end`, which must not cut through a character. */
  appendBuf: (buf: Uint8Array, start?: number, end?: number) => void;
  /**
   * Appends text that has already been decoded from UTF-8 by the tokenizer's
   * streaming validator. `sourceByteLength` is how many raw UTF-8 bytes the
   * text came from; it drives the tokenizer's byte-offset accounting and is
   * independent of the decoded string's length (a 3-byte CJK sequence becomes
   * one UTF-16 code unit).
   */
  appendText: (text: string, sourceByteLength: number) => void;
  // Appends a raw UTF-16 code unit directly to the string, bypassing
  // UTF-8 encoding entirely. Needed for unpaired surrogates: they are
  // valid to hold in a JS string (JS strings are just UTF-16 code unit
  // sequences) but have no valid UTF-8 byte representation, so
  // TextEncoder/TextDecoder round-tripping would replace them with
  // U+FFFD. Does not affect byteLength -- callers that use this must
  // account for the source bytes consumed themselves.
  appendCharCode: (code: number) => void;
  /** Discards everything appended so far, so the builder can be reused for the next token. */
  reset: () => void;
  /** The string that the appended content decodes to. */
  toString: () => string;
}

/**
 * Shared piece accumulation with bounded folding.
 *
 * Every decoded chunk is pushed as a string piece. Once the pending pieces
 * reach a small granularity they are joined and folded into `folded`, so a
 * very large string -- or one fed one byte at a time -- never retains one
 * separate JS string object and array slot per character (that was the RSS
 * blow-up behind the 16 MiB Chinese reply needing ~290 MiB extra). Folding
 * incrementally also keeps repeated {@linkcode toString} calls (one per
 * partial token when `emitPartialTokens` is on) linear overall instead of
 * re-joining the whole accumulated string each time.
 */
abstract class PieceStringBuilder implements StringBuilder {
  // fatal: true makes invalid byte sequences (e.g. a lead byte followed by a
  // non-continuation byte) throw instead of silently decoding to U+FFFD.
  // Used only for the complete, self-contained UTF-8 buffers produced for
  // `\uXXXX` escapes; literal stream bytes go through the tokenizer's
  // StrictUtf8Decoder.
  private decoder = new TextDecoder("utf-8", { fatal: true });
  private pieces: string[] = [];
  private folded = "";
  private pendingUnits = 0;
  public byteLength = 0;
  // Fold once the pending text reaches this many UTF-16 code units.
  private readonly foldUnits: number;

  protected constructor(foldUnits: number) {
    this.foldUnits = foldUnits;
  }

  public appendChar(char: number): void {
    this.pieces.push(String.fromCharCode(char));
    this.pendingUnits += 1;
    this.byteLength += 1;
    this.maybeFold();
  }

  public appendBuf(buf: Uint8Array, start = 0, end: number = buf.length): void {
    const text = this.decoder.decode(buf.subarray(start, end));
    this.pieces.push(text);
    this.pendingUnits += text.length;
    this.byteLength += end - start;
    this.maybeFold();
  }

  public appendText(text: string, sourceByteLength: number): void {
    if (text.length > 0) {
      this.pieces.push(text);
      this.pendingUnits += text.length;
    }
    this.byteLength += sourceByteLength;
    this.maybeFold();
  }

  public appendCharCode(code: number): void {
    this.pieces.push(String.fromCharCode(code));
    this.pendingUnits += 1;
    this.maybeFold();
  }

  public reset(): void {
    this.pieces = [];
    this.folded = "";
    this.pendingUnits = 0;
    this.byteLength = 0;
  }

  public toString(): string {
    this.fold();
    return this.folded;
  }

  private maybeFold(): void {
    // The piece-count cap keeps a flood of tiny pieces (one decoded character
    // per write under byte-at-a-time feeding) from accumulating even when each
    // piece is short.
    if (this.pendingUnits >= this.foldUnits || this.pieces.length >= 256) {
      this.fold();
    }
  }

  private fold(): void {
    if (this.pieces.length === 0) return;
    this.folded += this.pieces.join("");
    this.pieces = [];
    this.pendingUnits = 0;
  }
}

/**
 * A {@linkcode StringBuilder} that accumulates the token as JavaScript string
 * pieces. This is the default: it's the fastest option for the small strings
 * and numbers that dominate real JSON, while the bounded folding above keeps
 * huge values compact.
 */
export class NonBufferedString extends PieceStringBuilder {
  public constructor() {
    // ~16 KiB of UTF-16 text per fold: coarse enough that a 16 MiB Chinese
    // document folds only a few hundred times, fine-grained enough that the
    // live piece array stays tiny even under one-byte-at-a-time feeding.
    super(16 * 1024);
  }
}

/**
 * A {@linkcode StringBuilder} for callers that set `stringBufferSize` /
 * `numberBufferSize`. The option is still accepted and validated by the
 * tokenizer and tunes the fold granularity; accumulation itself goes through
 * the same compact piece path as the default builder, with all UTF-8
 * splitting and validation handled by the tokenizer's streaming decoder, so
 * the output is identical regardless of the buffer size or chunking.
 */
export class BufferedString extends PieceStringBuilder {
  public constructor(bufferSize: number) {
    super(Math.max(1024, bufferSize));
  }
}
