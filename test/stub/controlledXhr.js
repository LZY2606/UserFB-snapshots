/**
 * Controllable fake XMLHttpRequest for wait-for-submit demonstrations and tests.
 *
 * Unlike a network mock this lets the scenario script decide exactly when each request is
 * answered (and in which order). It implements only the surface used by `src/workers/httpRequest.ts`:
 * open / setRequestHeader / send / abort, readyState/status/response headers and the
 * onload/onerror/onabort/ontimeout/onprogress handlers plus `upload.onprogress`.
 *
 * Usage:
 *
 * ```js
 * const controller = new ControlledXhrController();
 * controller.install(); // replaces globalThis.XMLHttpRequest
 * // ... trigger FilePond stores ...
 * const request = controller.requests.at(-1);
 * controller.respond(request, 200, { 'Content-Type': 'text/plain' }, 'server-id-1');
 * controller.restore();
 * ```
 */

const READY_STATE = {
    UNSENT: 0,
    OPENED: 1,
    HEADERS_RECEIVED: 2,
    LOADING: 3,
    DONE: 4,
};

function headerString(headers) {
    return Object.entries(headers ?? {})
        .map(([name, value]) => `${name}: ${value}`)
        .join('\r\n');
}

export class ControlledXhrRequest {
    constructor(controller, xhr) {
        this.controller = controller;
        this.xhr = xhr;
        this.method = 'GET';
        this.url = '';
        this.headers = {};
        this.body = null;
        this.settled = false;
        this.aborted = false;
        this.createdAt = Date.now();
    }
}

export class ControlledXMLHttpRequest {
    constructor(controller) {
        this.__controller = controller;

        this.readyState = READY_STATE.UNSENT;
        this.responseType = '';
        this.withCredentials = false;
        this.timeout = 0;

        this.status = 0;
        this.statusText = '';
        this.response = '';
        this.responseText = '';
        this.__responseHeaders = '';

        this.onload = null;
        this.onerror = null;
        this.ontimeout = null;
        this.onabort = null;
        this.onprogress = null;

        // httpRequest attaches upload progress when there is a request body
        this.upload = {
            onprogress: null,
        };

        this.__record = null;
    }

    open(method, url) {
        this.readyState = READY_STATE.OPENED;
        this.__method = method;
        this.__url = url;
    }

    setRequestHeader(name, value) {
        this.__headers ??= {};
        this.__headers[name] = value;
    }

    getAllResponseHeaders() {
        return this.__responseHeaders;
    }

    getResponseHeader(name) {
        const match = this.__responseHeaders.match(
            new RegExp(`^${name.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}:\\s*(.*)$`, 'im')
        );
        return match ? match[1].trim() : null;
    }

    send(body) {
        this.readyState = READY_STATE.LOADING;
        this.__record = new ControlledXhrRequest(this.__controller, this);
        this.__record.method = this.__method ?? 'GET';
        this.__record.url = this.__url ?? '';
        this.__record.headers = { ...(this.__headers ?? {}) };
        this.__record.body = body;
        this.__controller.__requests.push(this.__record);
        this.__controller.__emit('request', this.__record);
    }

    abort() {
        if (this.readyState === READY_STATE.DONE) {
            return;
        }

        this.readyState = READY_STATE.DONE;
        if (this.__record) {
            this.__record.aborted = true;
        }

        // Faithful XHR behavior: abort reports `onabort`. Set `autoAbort: false` on the
        // controller to simulate a request whose response still arrives late (the client gave
        // up but the server processed the upload).
        if (this.__controller.autoAbort) {
            const handler = this.onabort;
            queueMicrotask(() => {
                try {
                    handler?.call(this, { type: 'abort', target: this });
                } catch {
                    // handler errors are surfaced by the store pipeline
                }
            });
        }
    }

    /** Internal: deliver a response to this XHR */
    __deliver({ status = 200, statusText = 'OK', headers = {}, body = '' } = {}) {
        this.status = status;
        this.statusText = statusText;
        this.__responseHeaders = headerString(headers);

        if (this.responseType === 'blob') {
            this.response =
                body instanceof Blob
                    ? body
                    : new Blob([body], { type: headers['Content-Type'] ?? '' });
        } else {
            this.response = body;
            this.responseText = typeof body === 'string' ? body : '';
        }

        this.readyState = READY_STATE.DONE;

        const handler = status >= 200 && status < 300 ? this.onload : this.onload;
        queueMicrotask(() => {
            try {
                handler?.call(this, { type: 'load', target: this });
            } catch (error) {
                // Report via onerror if a load handler throws? Keep behavior predictable: rethrow
                // asynchronously so test failures are visible.
                setTimeout(() => {
                    throw error;
                }, 0);
            }
        });
    }

    /** Internal: deliver a network error */
    __deliverError() {
        this.readyState = READY_STATE.DONE;
        queueMicrotask(() => {
            try {
                this.onerror?.call(this, { type: 'error', target: this });
            } catch (error) {
                setTimeout(() => {
                    throw error;
                }, 0);
            }
        });
    }
}

export class ControlledXhrController {
    /**
     * @param {object} options
     * @param {boolean} [options.autoAbort=true] when false, `xhr.abort()` does not fire
     *        `onabort`, allowing a late success response to be delivered manually.
     * @param {(request: ControlledXhrRequest) => void} [options.onRequest] called for every
     *        request as soon as it is sent.
     */
    constructor({ autoAbort = true, onRequest } = {}) {
        this.autoAbort = autoAbort;
        this.onRequest = onRequest ?? null;
        this.__requests = [];
        this.__originalXHR = null;

        const controller = this;
        this.XHR = class extends ControlledXMLHttpRequest {
            constructor() {
                super(controller);
            }
        };
    }

    /** All requests in send order */
    get requests() {
        return this.__requests.slice();
    }

    /** Requests that have not been answered yet */
    get pendingRequests() {
        return this.__requests.filter((request) => !request.settled);
    }

    __emit(_event, request) {
        this.onRequest?.(request);
    }

    /** Install the fake as the global XMLHttpRequest */
    install(globalObject = globalThis) {
        this.__originalXHR = globalObject.XMLHttpRequest;
        globalObject.XMLHttpRequest = this.XHR;
        return this;
    }

    /** Restore the original XMLHttpRequest */
    restore(globalObject = globalThis) {
        if (this.__originalXHR) {
            globalObject.XMLHttpRequest = this.__originalXHR;
        }
        this.__originalXHR = null;
    }

    /** Answers a request with an HTTP response (defaults to 200 text body) */
    respond(request, status = 200, headers = { 'Content-Type': 'text/plain' }, body = '') {
        if (!request || request.settled) {
            return;
        }
        request.settled = true;
        request.xhr.__deliver({ status, headers, body });
    }

    /** Answers the next pending request (optionally filtered) */
    respondNext(...args) {
        const filter = typeof args[0] === 'function' ? args.shift() : null;
        const request = this.pendingRequests.find((candidate) => !filter || filter(candidate));
        if (!request) {
            throw new Error('ControlledXhrController: no pending request to respond to');
        }
        this.respond(request, ...args);
        return request;
    }

    /** Fails a request with a network error */
    error(request) {
        if (!request || request.settled) {
            return;
        }
        request.settled = true;
        request.xhr.__deliverError();
    }

    /** Waits until `predicate(requests)` is true, polling on a short interval */
    async waitForRequests(predicate, { timeout = 2000, interval = 5 } = {}) {
        const started = Date.now();
        while (Date.now() - started < timeout) {
            if (predicate(this.__requests)) {
                return this.__requests;
            }
            await new Promise((resolve) => setTimeout(resolve, interval));
        }
        throw new Error(
            `ControlledXhrController.waitForRequests timed out. Requests: ${this.__requests
                .map(
                    (request) =>
                        `${request.method} ${request.url} (settled=${request.settled}, aborted=${request.aborted})`
                )
                .join(' | ')}`
        );
    }
}

/** Small helper used by scenarios to wait for a DOM/event condition */
export function waitForEvent(target, type, { timeout = 2000 } = {}) {
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
            target.removeEventListener(type, listener);
            reject(new Error(`Timed out waiting for event "${type}"`));
        }, timeout);

        const listener = (event) => {
            clearTimeout(timer);
            target.removeEventListener(type, listener);
            resolve(event);
        };

        target.addEventListener(type, listener, { once: false });
    });
}

export function tick(ms = 0) {
    return new Promise((resolve) => setTimeout(resolve, ms));
}
