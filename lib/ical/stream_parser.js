/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 * Portions Copyright (C) Philipp Kewisch */

import parse from "./parse.js";

/**
 * Incremental counterpart of {@link ICAL.parse}. Text can be handed over in
 * arbitrary pieces (for example as it arrives from a network response), and
 * every component nested directly below the top level component (VEVENT,
 * VTODO, VTIMEZONE, ...) is reported as soon as its END line was read.
 *
 * The components and errors produced are the same as calling
 * {@link ICAL.parse} on the concatenated input, no matter how the input was
 * split up.
 *
 * @example
 * let parser = new ICAL.StreamParser({
 *   oncomponent(jcal, line) {
 *     // jcal is e.g. ["vevent", [...], [...]], line is the 1-based line
 *     // number of its BEGIN line in the original input
 *   }
 * });
 * response.on("data", (text) => parser.write(text));
 * response.on("end", () => parser.end());
 *
 * @memberof ICAL
 */
class StreamParser {
  /**
   * @param {Object=} options
   * @param {Function=} options.oncomponent   Called with (jcal, line) for each
   *                                           completed second level component
   */
  constructor(options) {
    options = options || {};
    this.oncomponent = options.oncomponent || function() {};

    this._buffer = '';
    this._pos = -1;
    this._line = '';
    this._lineOffset = 0;
    this._lineStarts = [0];
    this._beginOffsets = [];
    this._error = null;
    this._ended = false;

    let root = [];
    this._state = { component: root, stack: [root] };
  }

  /**
   * Feed the next piece of input.
   *
   * @param {String} chunk
   * @throws {ICAL.parse.ParserError} with a `line` property
   */
  write(chunk) {
    if (this._error) {
      throw this._error;
    }
    if (this._ended) {
      throw new Error('write() after end()');
    }
    if (!chunk) {
      return;
    }
    this._buffer += chunk;
    this._scan(false);
  }

  /**
   * Signal the end of the input and process whatever is left.
   *
   * @throws {ICAL.parse.ParserError} with a `line` property
   */
  end() {
    if (this._error) {
      throw this._error;
    }
    if (this._ended) {
      return;
    }
    this._ended = true;
    this._scan(true);

    let line = this._line.trim();
    this._line = '';
    if (line.length) {
      this._dispatch(line, this._lineOffset);
    }

    if (this._state.stack.length > 1) {
      this._fail(new parse.ParserError(
        'invalid ical body. component began but did not end'
      ), null);
    }
  }

  _scan(final) {
    let buffer = this._buffer;
    let len = buffer.length;

    if (this._pos === -1) {
      let start = buffer.search(/[^ \t]/);
      if (start === -1) {
        if (!final) {
          return;
        }
        start = len;
      }
      this._pos = start;
    }

    while (this._pos < len) {
      let lineStart = this._pos;
      let nl = buffer.indexOf('\n', lineStart);
      let contentEnd, next;

      if (nl === -1) {
        if (!final) {
          return;
        }
        contentEnd = len;
        next = len;
      } else {
        contentEnd = (nl > 0 && buffer[nl - 1] === '\r') ? nl - 1 : nl;
        next = nl + 1;
        this._lineStarts.push(next);
      }

      let first = buffer[lineStart];
      if (first === ' ' || first === '\t') {
        this._line += buffer.slice(lineStart + 1, contentEnd);
      } else {
        this._flush();
        this._line = buffer.slice(lineStart, contentEnd);
        this._lineOffset = lineStart;
      }
      this._pos = next;

      if (!final) {
        let following = buffer[next];
        if (following !== ' ' && following !== '\t') {
          this._flush();
        }
      }
    }
  }

  _flush() {
    let line = this._line;
    this._line = '';
    if (line) {
      this._dispatch(line, this._lineOffset);
    }
  }

  _dispatch(line, offset) {
    let state = this._state;
    let depth = state.stack.length;
    let current = state.component;

    try {
      parse._handleContentLine(line, state);
    } catch (e) {
      this._fail(e, offset);
    }

    if (state.stack.length > depth) {
      this._beginOffsets.push(offset);
    } else if (state.stack.length < depth) {
      let beginOffset = this._beginOffsets.pop();
      if (depth === 3) {
        this.oncomponent(current, this._lineAt(beginOffset));
      }
    }
  }

  _fail(error, offset) {
    if (offset !== null && offset !== undefined) {
      error.line = this._lineAt(offset);
    } else if (!('line' in error)) {
      error.line = null;
    }
    this._error = error;
    throw error;
  }

  _lineAt(offset) {
    let starts = this._lineStarts;
    let lo = 0;
    let hi = starts.length - 1;
    while (lo < hi) {
      let mid = (lo + hi + 1) >> 1;
      if (starts[mid] <= offset) {
        lo = mid;
      } else {
        hi = mid - 1;
      }
    }
    return lo + 1;
  }
}

export default StreamParser;
