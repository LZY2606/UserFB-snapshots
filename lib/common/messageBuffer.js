"use strict";
/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Microsoft Corporation. All rights reserved.
 *  Licensed under the MIT License. See License.txt in the project root for license information.
 *--------------------------------------------------------------------------------------------*/
Object.defineProperty(exports, "__esModule", { value: true });
exports.AbstractMessageBuffer = void 0;
const CR = 13;
const LF = 10;
const CRLF = '\r\n';
/**
 * A queue of immutable byte chunks with a logical read position.
 *
 * Chunks are appended as they arrive instead of being merged into a growing
 * tail buffer. Merging every small chunk into the last chunk (copying the
 * whole accumulated tail on each append) is quadratic in the number of
 * chunks and makes reading a multi-megabyte message fed in tens-of-bytes
 * pieces take seconds. Reads consume bytes from the front of the queue:
 * bytes that live in a single chunk are returned as a slice (zero copy),
 * bytes spanning several chunks are assembled into one allocated buffer
 * (a single linear copy). Consumed chunk references are dropped with a
 * single array compaction per read so the queue stays linear in size.
 */
class AbstractMessageBuffer {
    _encoding;
    _chunks;
    /** Index of the first chunk that still contains unconsumed bytes. */
    _head;
    _totalLength;
    constructor(encoding = 'utf-8') {
        this._encoding = encoding;
        this._chunks = [];
        this._head = 0;
        this._totalLength = 0;
    }
    get encoding() {
        return this._encoding;
    }
    append(chunk) {
        const toAppend = typeof chunk === 'string' ? this.fromString(chunk, this._encoding) : chunk;
        this._chunks.push(toAppend);
        this._totalLength += toAppend.byteLength;
    }
    tryReadHeaders(lowerCaseKeys = false) {
        if (this._chunks.length === 0) {
            return undefined;
        }
        let state = 0;
        let chunkIndex = this._head;
        let offset = 0;
        /** Number of bytes from the queue head up to and including the terminating LF. */
        let headerByteCount = 0;
        row: while (chunkIndex < this._chunks.length) {
            const chunk = this._chunks[chunkIndex];
            offset = 0;
            while (offset < chunk.length) {
                const value = chunk[offset];
                switch (value) {
                    case CR:
                        switch (state) {
                            case 0:
                                state = 1;
                                break;
                            case 2:
                                state = 3;
                                break;
                            default:
                                state = 0;
                        }
                        break;
                    case LF:
                        switch (state) {
                            case 1:
                                state = 2;
                                break;
                            case 3:
                                state = 4;
                                offset++;
                                headerByteCount += offset;
                                break row;
                            default:
                                state = 0;
                        }
                        break;
                    default:
                        state = 0;
                }
                offset++;
            }
            headerByteCount += chunk.byteLength;
            chunkIndex++;
        }
        if (state !== 4) {
            return undefined;
        }
        // The buffer contains the two CRLF at the end. So we will
        // have two empty lines after the split at the end as well.
        const buffer = this._read(headerByteCount);
        const result = new Map();
        const headers = this.toString(buffer, 'ascii').split(CRLF);
        if (headers.length < 2) {
            return result;
        }
        for (let i = 0; i < headers.length - 2; i++) {
            const header = headers[i];
            const index = header.indexOf(':');
            if (index === -1) {
                throw new Error(`Message header must separate key and value using ':'\n${header}`);
            }
            const key = header.substr(0, index);
            const value = header.substr(index + 1).trim();
            result.set(lowerCaseKeys ? key.toLowerCase() : key, value);
        }
        return result;
    }
    tryReadBody(length) {
        if (this._totalLength < length) {
            return undefined;
        }
        return this._read(length);
    }
    get numberOfBytes() {
        return this._totalLength;
    }
    _read(byteCount) {
        if (byteCount === 0) {
            return this.emptyBuffer();
        }
        if (byteCount > this._totalLength) {
            throw new Error(`Cannot read so many bytes!`);
        }
        // All consumed prefixes are compacted away at the end of every read,
        // so the queue head is always the first unconsumed chunk on entry.
        const first = this._chunks[this._head];
        if (first.byteLength === byteCount) {
            // super fast path, precisely first chunk must be returned
            const chunk = first;
            this._head++;
            this._totalLength -= byteCount;
            this.compact();
            return this.asNative(chunk);
        }
        if (first.byteLength > byteCount) {
            // fast path, the reading is entirely within the first chunk
            const chunk = first;
            const result = this.asNative(chunk, byteCount);
            this._chunks[this._head] = chunk.slice(byteCount);
            this._totalLength -= byteCount;
            return result;
        }
        const result = this.allocNative(byteCount);
        let resultOffset = 0;
        let remaining = byteCount;
        while (remaining > 0) {
            const chunk = this._chunks[this._head];
            if (chunk.byteLength > remaining) {
                // this chunk will survive
                const chunkPart = chunk.slice(0, remaining);
                result.set(chunkPart, resultOffset);
                resultOffset += remaining;
                this._chunks[this._head] = chunk.slice(remaining);
                this._totalLength -= remaining;
                remaining = 0;
            }
            else {
                // this chunk will be entirely read
                result.set(chunk, resultOffset);
                resultOffset += chunk.byteLength;
                this._head++;
                this._totalLength -= chunk.byteLength;
                remaining -= chunk.byteLength;
            }
        }
        this.compact();
        return result;
    }
    /**
     * Drops the fully consumed prefix of the chunk queue. Called once per
     * read so that the array does not retain consumed chunks and traversal
     * stays bounded by the number of chunks not yet read.
     */
    compact() {
        if (this._head > 0) {
            this._chunks.splice(0, this._head);
            this._head = 0;
        }
    }
}
exports.AbstractMessageBuffer = AbstractMessageBuffer;
