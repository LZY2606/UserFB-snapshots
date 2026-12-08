/**
 * A WebVTT line terminator consists of one of the following:
 *
 * - A U+000D CARRIAGE RETURN U+000A LINE FEED (CRLF) character pair.
 * - A single U+000A LINE FEED (LF) character.
 * - A single U+000D CARRIAGE RETURN (CR) character.
 */
export const LINE_TERMINATOR_RE = /\r?\n|\r/gm;

/**
 * Splits text into lines while respecting UTF-16/line-terminator boundaries across chunks. If a
 * chunk ends with a lone `\r` it's held back until we know whether the next chunk starts with a
 * `\n` (making it a CRLF pair) or not (making it a CR terminator). This ensures splitting a
 * stream chunk-by-chunk produces exactly the same lines as splitting the whole text at once.
 */
export class LineSplitter {
  private _buffer = '';
  private _scanned = 0;

  write(text: string): string[] {
    if (!text) return [];
    this._buffer += text;
    return this._split(false);
  }

  /**
   * Returns the remaining line(s) once the input has ended. The final remainder (possibly an
   * empty string) is included so it matches `String.prototype.split(LINE_TERMINATOR_RE)`.
   */
  end(): string[] {
    return this._split(true);
  }

  private _split(eof: boolean): string[] {
    const buffer = this._buffer,
      lines: string[] = [],
      length = buffer.length;

    let start = 0,
      i = this._scanned;

    while (i < length) {
      const code = buffer.charCodeAt(i);

      if (code === 10 /* LF */) {
        lines.push(buffer.slice(start, i));
        i += 1;
        start = i;
      } else if (code === 13 /* CR */) {
        if (i + 1 < length) {
          lines.push(buffer.slice(start, i));
          i += buffer.charCodeAt(i + 1) === 10 ? 2 : 1;
          start = i;
        } else if (eof) {
          lines.push(buffer.slice(start, i));
          i += 1;
          start = i;
        } else {
          // A trailing CR may be the first half of a CRLF pair split across chunks.
          break;
        }
      } else {
        i += 1;
      }
    }

    if (eof) {
      lines.push(buffer.slice(start));
      this._buffer = '';
      this._scanned = 0;
    } else if (start > 0) {
      this._buffer = buffer.slice(start);
      this._scanned = i - start;
    } else {
      this._scanned = i;
    }

    return lines;
  }
}

export class TextLineTransformStream implements TransformStream<Uint8Array, string> {
  readonly writable: WritableStream<Uint8Array>;
  readonly readable: ReadableStream<string>;

  constructor(encoding: string) {
    const transformer = new TextStreamLineIterator(encoding);

    this.writable = new WritableStream<Uint8Array>({
      write(chunk) {
        transformer.transform(chunk);
      },
      close() {
        transformer.close();
      },
    });

    this.readable = new ReadableStream<string>({
      start(controller) {
        transformer.onLine = (line) => controller.enqueue(line);
        transformer.onClose = () => controller.close();
      },
    });
  }
}

export class TextStreamLineIterator {
  private _splitter = new LineSplitter();
  private _decoder: TextDecoder;

  onLine!: (line: string) => void;
  onClose!: () => void;

  constructor(encoding: string) {
    this._decoder = new TextDecoder(encoding);
  }

  transform(chunk: Uint8Array) {
    const lines = this._splitter.write(this._decoder.decode(chunk, { stream: true }));
    for (let i = 0; i < lines.length; i++) this.onLine(lines[i]);
  }

  close() {
    const lines = this._splitter.write(this._decoder.decode());
    for (let i = 0; i < lines.length; i++) this.onLine(lines[i]);
    const trailing = this._splitter.end();
    for (let i = 0; i < trailing.length; i++) this.onLine(trailing[i]);
    this.onClose();
  }
}

/**
 * Creates a `TextDecoder` that flushes any pending bytes at the end of the stream the same way
 * decoding the entire byte sequence at once would (i.e. incomplete sequences become U+FFFD).
 */
export function createLineParser(encoding: string) {
  const decoder = new TextDecoder(encoding),
    splitter = new LineSplitter();

  return {
    write(chunk: Uint8Array): string[] {
      return splitter.write(decoder.decode(chunk, { stream: true }));
    },
    end(): string[] {
      return splitter.write(decoder.decode()).concat(splitter.end());
    },
  };
}
