/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Microsoft Corporation. All rights reserved.
 *  Licensed under the MIT License. See License.txt in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

import RAL from './ral';

const CR: number = 13;
const LF: number = 10;
const CRLF: string = '\r\n';
const InitialBufferSize: number = 1024;

export abstract class AbstractMessageBuffer implements RAL.MessageBuffer {

	private _encoding: RAL.MessageBufferEncoding;
	private _buffer: Uint8Array;
	private _start: number;
	private _totalLength: number;

	constructor(encoding: RAL.MessageBufferEncoding = 'utf-8') {
		this._encoding = encoding;
		this._buffer = this.emptyBuffer();
		this._start = 0;
		this._totalLength = 0;
	}

	protected abstract emptyBuffer(): Uint8Array;
	protected abstract fromString(value: string, encoding: RAL.MessageBufferEncoding): Uint8Array;
	protected abstract toString(value: Uint8Array, encoding: RAL.MessageBufferEncoding): string;
	protected abstract asNative(buffer: Uint8Array, length?: number): Uint8Array;
	protected abstract allocNative(length: number): Uint8Array;

	public get encoding(): RAL.MessageBufferEncoding {
		return this._encoding;
	}

	public append(chunk: Uint8Array | string) {
		const toAppend = typeof chunk === 'string' ? this.fromString(chunk, this._encoding) : chunk;
		const chunkLength = toAppend.byteLength;
		if (chunkLength === 0) {
			return;
		}

		let start = this._start;
		const end = start + this._totalLength;
		const needed = this._totalLength + chunkLength;
		const buffer = this._buffer;

		if (buffer.byteLength < needed) {
			// The current buffer is too small. Allocate a larger one and move
			// the pending bytes to the front. Growing geometrically keeps the
			// total amount of copying linear in the number of appended bytes.
			let capacity = buffer.byteLength === 0 ? Math.max(needed, InitialBufferSize) : buffer.byteLength;
			while (capacity < needed) {
				capacity *= 2;
			}
			const grown = this.allocNative(capacity);
			grown.set(buffer.subarray(start, end), 0);
			this._buffer = grown;
			start = 0;
		} else if (start > 0 && buffer.byteLength - end < chunkLength) {
			// There is enough room overall but not at the end. Move the pending
			// bytes back to the front to reclaim the consumed prefix.
			buffer.set(buffer.subarray(start, end), 0);
			start = 0;
		}

		this._buffer.set(toAppend, start + this._totalLength);
		this._start = start;
		this._totalLength = needed;
	}

	public tryReadHeaders(lowerCaseKeys: boolean = false): Map<string, string> | undefined {
		if (this._totalLength === 0) {
			return undefined;
		}
		const buffer = this._buffer;
		const start = this._start;
		const end = start + this._totalLength;
		let state = 0;
		let headerEnd = -1;
		for (let offset = start; offset < end; offset++) {
			const value = buffer[offset];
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
							headerEnd = offset + 1;
							break;
						default:
							state = 0;
					}
					break;
				default:
					state = 0;
			}
			if (state === 4) {
				break;
			}
		}
		if (state !== 4) {
			return undefined;
		}

		// The buffer contains the two CRLF at the end. So we will
		// have two empty lines after the split at the end as well.
		const headerBuffer = this._read(headerEnd - start);
		const result: Map<string, string> = new Map();
		const headers = this.toString(headerBuffer, 'ascii').split(CRLF);
		if (headers.length < 2) {
			return result;
		}
		for (let i = 0; i < headers.length - 2; i++) {
			const header = headers[i];
			const index: number = header.indexOf(':');
			if (index === -1) {
				throw new Error(`Message header must separate key and value using ':'\n${header}`);
			}
			const key = header.substr(0, index);
			const value = header.substr(index + 1).trim();
			result.set(lowerCaseKeys ? key.toLowerCase() : key, value);
		}
		return result;
	}

	public tryReadBody(length: number): Uint8Array | undefined {
		if (this._totalLength < length) {
			return undefined;
		}

		return this._read(length);
	}

	public get numberOfBytes(): number {
		return this._totalLength;
	}

	private _read(byteCount: number): Uint8Array {

		if (byteCount === 0) {
			return this.emptyBuffer();
		}

		if (byteCount > this._totalLength) {
			throw new Error(`Cannot read so many bytes!`);
		}

		const start = this._start;
		const result = this.allocNative(byteCount);
		result.set(this._buffer.subarray(start, start + byteCount), 0);
		this._start = start + byteCount;
		this._totalLength -= byteCount;
		if (this._totalLength === 0) {
			// Everything was consumed. Reset to the beginning so the next
			// append can reuse the (possibly large) allocated buffer.
			this._start = 0;
		}
		return result;
	}
}
