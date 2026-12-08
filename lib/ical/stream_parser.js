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
    this._lineBegin = 0;
    this._lineNo = 1;
    this._beginLines = [];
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
    // Drop what was already consumed so the retained memory stays
    // proportional to the longest line, not to the size of the stream.
    if (this._pos > 0) {
      this._buffer = this._buffer.slice(this._pos);
      this._pos = 0;
    }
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
    this._buffer = '';

    let line = this._line.trim();
    this._line = '';
    if (line.length) {
      this._dispatch(line, this._lineBegin);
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
          // Only whitespace so far. It can never become part of a content
          // line, so just count the physical lines and drop it.
          for (let i = 0; i < len; i++) {
            if (buffer[i] === '\n') {
              this._lineNo++;
            }
          }
          this._buffer = '';
          return;
        }
        start = len;
      } else {
        // Count the physical lines hidden in the skipped leading whitespace.
        for (let i = 0; i < start; i++) {
          if (buffer[i] === '\n') {
            this._lineNo++;
          }
        }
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
      }

      let first = buffer[lineStart];
      if (first === ' ' || first === '\t') {
        this._line += buffer.slice(lineStart + 1, contentEnd);
      } else {
        this._flush();
        this._line = buffer.slice(lineStart, contentEnd);
        this._lineBegin = this._lineNo;
      }
      this._pos = next;
      if (nl !== -1) {
        this._lineNo++;
      }

      // Dispatch the pending line once the next character proves it is not
      // a folded continuation. If the buffer ends right here the next chunk
      // may still start with a space or tab, so it has to wait.
      if (!final && next < len) {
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
      this._dispatch(line, this._lineBegin);
    }
  }

  _dispatch(line, lineNo) {
    let state = this._state;
    let depth = state.stack.length;
    let current = state.component;

    try {
      parse._handleContentLine(line, state);
    } catch (e) {
      this._fail(e, lineNo);
    }

    if (state.stack.length > depth) {
      this._beginLines.push(lineNo);
    } else if (state.stack.length < depth) {
      let beginLine = this._beginLines.pop();
      if (depth === 3) {
        // The component was reported, so it no longer needs to be kept
        // around as a child of its parent.
        state.component[2].pop();
        this.oncomponent(current, beginLine);
      }
    }
  }

  _fail(error, lineNo) {
    if (lineNo !== null && lineNo !== undefined) {
      error.line = lineNo;
    } else if (!('line' in error)) {
      error.line = null;
    }
    this._error = error;
    throw error;
  }
}

export default StreamParser;
