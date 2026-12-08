/* --------------------------------------------------------------------------------------------
 * Copyright (c) Microsoft Corporation. All rights reserved.
 * Licensed under the MIT License. See License.txt in the project root for license information.
 * ------------------------------------------------------------------------------------------ */

import RAL from './ral';

interface Thunk<T> {
	(): T;
}

interface Waiting<T> {
	thunk: Thunk<T | PromiseLike<T>>;
	resolve: (value: T | PromiseLike<T>) => void;
	reject: (reason?: any) => void;
}

export class Semaphore<T = void> {

	private _capacity: number;
	private _active: number;
	private _waiting: Waiting<T>[];
	private _waitingHead: number;
	private _drainScheduled: boolean;

	public constructor(capacity: number = 1) {
		if (capacity <= 0) {
			throw new Error('Capacity must be greater than 0');
		}
		this._capacity = capacity;
		this._active = 0;
		this._waiting = [];
		this._waitingHead = 0;
		this._drainScheduled = false;
	}

	public lock(thunk: () => T | PromiseLike<T>): Promise<T> {
		return new Promise((resolve, reject) => {
			if (this._waitingHead === this._waiting.length && this._active < this._capacity) {
				// Nothing is queued and there is spare capacity, so run the thunk
				// right away instead of paying for a timer round trip. This keeps
				// an uncontended semaphore cheap, which matters for the per
				// message read/write path.
				this._active++;
				this.run(thunk, resolve, reject);
				return;
			}
			this._waiting.push({ thunk, resolve, reject });
			if (!this._drainScheduled) {
				this._drainScheduled = true;
				RAL().timer.setImmediate(() => this.drain());
			}
		});
	}

	public get active(): number {
		return this._active;
	}

	private run(thunk: () => T | PromiseLike<T>, resolve: (value: T | PromiseLike<T>) => void, reject: (reason?: any) => void): void {
		try {
			Promise.resolve(thunk()).then((value) => {
				this._active--;
				resolve(value);
				this.pump();
			}, (err) => {
				this._active--;
				reject(err);
				this.pump();
			});
		} catch (err) {
			// A thunk that throws synchronously must not pump inline: a batch
			// of such thunks would then recurse without bound. Defer instead.
			this._active--;
			reject(err);
			if (!this._drainScheduled && this._waitingHead < this._waiting.length) {
				this._drainScheduled = true;
				RAL().timer.setImmediate(() => this.drain());
			}
		}
	}

	private pump(): void {
		// Start queued thunks while capacity is available. Since completion
		// handlers call this again, a full batch drains as a chain of
		// microtasks instead of one event loop turn per element.
		while (this._active < this._capacity && this._waitingHead < this._waiting.length) {
			const next = this._waiting[this._waitingHead++];
			this._active++;
			if (this._active > this._capacity) {
				throw new Error(`Too many thunks active`);
			}
			this.run(next.thunk, next.resolve, next.reject);
		}
		if (this._waitingHead === this._waiting.length) {
			// All queued entries are gone. Reset the queue and the head index so
			// the backing array doesn't grow without bound.
			this._waiting = [];
			this._waitingHead = 0;
		}
	}

	private drain(): void {
		this._drainScheduled = false;
		this.pump();
	}
}
