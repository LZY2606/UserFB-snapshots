'use strict';

/**
 * TCP / TLS transport
 */

const net = require('net');
const tls = require('tls');
const EventEmitter = require('events').EventEmitter;
const SocksClient = require('socks').SocksClient;
const iconv = require('iconv-lite');

const SOCK_DISCONNECTED = 0;
const SOCK_CONNECTING = 1;
const SOCK_CONNECTED = 2;

// At or below this many bytes in the region being searched it is faster to
// scan for the newline in plain JS rather than paying Buffer.indexOf()'s C++
// entry cost.
const SMALL_CHUNK_BYTES = 8;

// Initial size of the growable incoming scratch buffer.
const INITIAL_READ_CAP = 4096;

module.exports = class Connection extends EventEmitter {
    constructor(options) {
        super();

        this.options = options || {};

        this.socket = null;
        this.state = SOCK_DISCONNECTED;
        this.last_socket_error = null;
        this.socket_events = [];

        this.encoding = 'utf8';

        this._resetIncomingBuffer();
    }

    // Pending bytes live in one growable scratch buffer instead of being
    // re-concatenated on every data event. With 1-8 byte TCP segments the old
    // Buffer.concat() approach copied every buffered byte once per segment
    // (quadratic work per line). _read_buf holds the in-progress line(s),
    // _read_start is the first unread byte and _read_len is the write cursor.
    _resetIncomingBuffer() {
        this._read_cap = INITIAL_READ_CAP;
        this._read_buf = Buffer.allocUnsafe(this._read_cap);
        this._read_start = 0;
        this._read_len = 0;
        this._incoming_buffer = null;
    }

    // incoming_buffer exposes the still-unread bytes as a plain Buffer, as the
    // previous implementation did.
    get incoming_buffer() {
        if (this._incoming_buffer === null) {
            this._incoming_buffer = (this._read_len > this._read_start) ?
                this._read_buf.subarray(this._read_start, this._read_len) :
                Buffer.from('');
        }
        return this._incoming_buffer;
    }

    set incoming_buffer(value) {
        // External code may replace the pending buffer directly (eg. tests).
        this._read_start = 0;
        this._read_len = 0;

        if (value && value.length) {
            if (value.length > this._read_cap) {
                let cap = this._read_cap;
                while (value.length > cap) {
                    cap *= 2;
                }
                this._read_buf = Buffer.allocUnsafe(cap);
                this._read_cap = cap;
            }
            value.copy(this._read_buf, 0);
            this._read_len = value.length;
        }

        this._incoming_buffer = null;
    }

    // Move the unread suffix to the front of the scratch buffer.
    _compactReadBuffer() {
        if (this._read_start === 0) {
            return;
        }

        this._read_buf.copy(this._read_buf, 0, this._read_start, this._read_len);
        this._read_len -= this._read_start;
        this._read_start = 0;
        this._incoming_buffer = null;
    }

    // Make room for `extra` more bytes, compacting the consumed prefix first
    // and then growing geometrically.
    _growReadBuffer(extra) {
        this._compactReadBuffer();

        if (this._read_len + extra > this._read_cap) {
            let cap = this._read_cap;
            while (this._read_len + extra > cap) {
                cap *= 2;
            }
            const grown = Buffer.allocUnsafe(cap);
            this._read_buf.copy(grown, 0, 0, this._read_len);
            this._read_buf = grown;
            this._read_cap = cap;
            this._incoming_buffer = null;
        }
    }

    isConnected() {
        return this.state === SOCK_CONNECTED;
    }

    writeLine(line, cb) {
        if (this.socket && this.isConnected()) {
            if (this.encoding !== 'utf8') {
                this.socket.write(iconv.encode(line + '\r\n', this.encoding), cb);
            } else {
                this.socket.write(line + '\r\n', cb);
            }
        } else {
            this.debugOut('writeLine() called when not connected');

            if (cb) {
                process.nextTick(cb);
            }
        }
    }

    debugOut(out) {
        this.emit('debug', 'NetTransport ' + out);
    }

    _bindEvent(obj, event, fn) {
        obj.on(event, fn);
        const unbindEvent = () => {
            obj.off(event, fn);
        };
        this.socket_events.push(unbindEvent);
        return unbindEvent;
    }

    _unbindEvents() {
        this.socket_events.forEach(fn => fn());
    }

    connect() {
        const options = this.options;
        const ircd_host = options.host;
        const ircd_port = options.port || 6667;
        let sni;

        this.debugOut('connect()');

        this.disposeSocket();
        this.requested_disconnect = false;
        this._resetIncomingBuffer();

        // Include server name (SNI) if provided host is not an IP address
        if (!this.getAddressFamily(ircd_host)) {
            sni = ircd_host;
        }

        if (!options.encoding || !this.setEncoding(options.encoding)) {
            this.setEncoding('utf8');
        }

        this.state = SOCK_CONNECTING;
        this.debugOut('Connecting socket..');

        if (options.socks) {
            this.debugOut('Using SOCKS proxy');
            this.socket = null;

            SocksClient.createConnection({
                proxy: {
                    host: options.socks.host,
                    port: options.socks.port || 8080,
                    type: 5, // Proxy version (4 or 5)

                    userId: options.socks.user,
                    password: options.socks.pass,
                },

                command: 'connect',

                destination: {
                    host: ircd_host,
                    port: ircd_port,
                }
            }).then(info => {
                let connection = info.socket;
                if (options.tls || options.ssl) {
                    connection = tls.connect({
                        socket: connection,
                        servername: sni,
                        rejectUnauthorized: options.rejectUnauthorized,
                        key: options.client_certificate && options.client_certificate.private_key,
                        cert: options.client_certificate && options.client_certificate.certificate,
                    });
                }
                this.socket = connection;
                this.debugOut('SOCKS connection established.');
                this._onSocketCreate(options, connection);
            }).catch(this.onSocketError.bind(this));
        } else {
            let socket = null;
            if ((options.tls || options.ssl) && options.path) {
                socket = this.socket = tls.connect({
                    path: options.path,
                    rejectUnauthorized: options.rejectUnauthorized,
                    key: options.client_certificate && options.client_certificate.private_key,
                    cert: options.client_certificate && options.client_certificate.certificate,
                });
            } else if (options.tls || options.ssl) {
                socket = this.socket = tls.connect({
                    servername: sni,
                    host: ircd_host,
                    port: ircd_port,
                    rejectUnauthorized: options.rejectUnauthorized,
                    key: options.client_certificate && options.client_certificate.private_key,
                    cert: options.client_certificate && options.client_certificate.certificate,
                    localAddress: options.outgoing_addr,
                    family: this.getAddressFamily(options.outgoing_addr)
                });
            } else if (options.path) {
                socket = this.socket = net.connect({
                    path: options.path
                });
            } else {
                socket = this.socket = net.connect({
                    host: ircd_host,
                    port: ircd_port,
                    localAddress: options.outgoing_addr,
                    family: this.getAddressFamily(options.outgoing_addr)
                });
            }
            this._onSocketCreate(options, socket);
        }
    }

    _onSocketCreate(options, socket) {
        this.debugOut('Socket created!');
        if (options.ping_interval > 0 && options.ping_timeout > 0) {
            socket.setTimeout((options.ping_interval + options.ping_timeout) * 1000);
        }

        // We need the raw socket connect event.
        // It seems SOCKS gives us the socket in an already open state! Deal with that:
        if (socket.readyState !== 'opening') {
            this.onSocketRawConnected();
            if (!(socket instanceof tls.TLSSocket)) {
                this.onSocketFullyConnected();
            }
        } else {
            this._bindEvent(socket, 'connect', this.onSocketRawConnected.bind(this));
        }
        this._bindEvent(
            socket,
            socket instanceof tls.TLSSocket ? 'secureConnect' : 'connect',
            this.onSocketFullyConnected.bind(this)
        );
        this._bindEvent(socket, 'close', this.onSocketClose.bind(this));
        this._bindEvent(socket, 'error', this.onSocketError.bind(this));
        this._bindEvent(socket, 'data', this.onSocketData.bind(this));
        this._bindEvent(socket, 'timeout', this.onSocketTimeout.bind(this));
    }

    // Called when the socket is connected and before any TLS handshaking if applicable.
    // This is when it's ideal to read socket pairs for identd.
    onSocketRawConnected() {
        this.debugOut('socketRawConnected()');
        this.state = SOCK_CONNECTED;
        this.emit('extra', 'raw socket connected', (this.socket.socket || this.socket));
    }

    // Called when the socket is connected and ready to start sending/receiving data.
    onSocketFullyConnected() {
        this.debugOut('socketFullyConnected()');
        this.last_socket_error = null;
        this.emit('open');
    }

    onSocketClose() {
        this.debugOut('socketClose()');
        this.state = SOCK_DISCONNECTED;
        this.emit('close', this.last_socket_error ? this.last_socket_error : false);
    }

    onSocketError(err) {
        this.debugOut('socketError() ' + err.message);
        this.last_socket_error = err;
        // this.emit('error', err);

        // With a SOCKS proxy there is no socket until createConnection() resolves, so a
        // rejection here has nothing bound to it: no 'close' is emitted, Connection's
        // socketClose() never runs, and no reconnect is ever scheduled. Emit the close
        // ourselves so the normal backoff applies, as the direct path already gets from
        // _onSocketCreate().
        if (!this.socket) {
            this.onSocketClose();
        }
    }

    onSocketTimeout() {
        this.debugOut('socketTimeout()');
        this.close(true);
    }

    onSocketData(data) {
        const dlen = data.length;

        // Make sure the new bytes fit, compacting the consumed prefix and
        // growing geometrically if needed.
        if (this._read_len + dlen > this._read_cap) {
            this._growReadBuffer(dlen);
        }

        // A '\n' is a single byte, so any delimiter for the pending line can
        // only be inside the bytes appended here; the unread prefix already had
        // no newline. Searching just the appended region keeps work linear per
        // byte even when the network delivers 1-8 byte segments.
        const append_start = this._read_len;
        data.copy(this._read_buf, this._read_len);
        this._read_len += dlen;
        this._incoming_buffer = null;

        const buf = this._read_buf;
        const end = this._read_len;
        let search = append_start;
        let nl;

        // Buffer.indexOf() pays a C++ entry cost on every call regardless of
        // size, so scan a tiny region directly in JS and use native search for
        // a large one.
        if (end - search <= SMALL_CHUNK_BYTES) {
            for (;;) {
                nl = -1;
                for (let i = search; i < end; i++) {
                    if (buf[i] === 0x0A) {
                        nl = i;
                        break;
                    }
                }
                if (nl === -1) {
                    break;
                }
                this._emitScratchLine(nl + 1);
                search = this._read_start;
            }
        } else {
            while ((nl = buf.indexOf(0x0A, search)) !== -1 && nl < end) {
                this._emitScratchLine(nl + 1);
                search = this._read_start;
            }
        }

        // Reclaim the consumed prefix once half the scratch buffer is spent, so
        // a long line keeps the buffer bounded without copying on every line.
        if (this._read_start > 0 && this._read_start >= this._read_cap / 2) {
            this._compactReadBuffer();
        }
    }

    // Emit one complete line whose newline is the byte just before line_end.
    _emitScratchLine(line_end) {
        const line_buffer = this._read_buf.subarray(this._read_start, line_end);
        this._read_start = line_end;
        this._incoming_buffer = null;
        this.emit('line', this._decodeLine(line_buffer));
    }

    _decodeLine(line_buffer) {
        // Buffer.toString() skips iconv-lite's per-call codec lookup and is
        // measurably faster for UTF-8 (the default and overwhelmingly common
        // encoding). Other encodings keep going through iconv-lite.
        if (this.encoding === 'utf8') {
            return line_buffer.toString('utf8');
        }
        return iconv.decode(line_buffer, this.encoding);
    }

    disposeSocket() {
        this.debugOut('disposeSocket() connected=' + this.isConnected());

        if (this.socket && this.state !== SOCK_DISCONNECTED) {
            this.socket.destroy();
        }

        if (this.socket) {
            this._unbindEvents();
            this.socket = null;
        }
    }

    close(force) {
        if (!this.socket) {
            this.debugOut('close() called with no socket');
            return;
        }

        // Cleanly close the socket if we can
        if (this.state === SOCK_CONNECTING || force) {
            this.debugOut('close() destroying');
            this.socket.destroy();
        } else if (this.state === SOCK_CONNECTED) {
            this.debugOut('close() ending');
            this.socket.end();
        }
    }

    setEncoding(encoding) {
        let encoded_test;

        this.debugOut('Connection.setEncoding() encoding=' + encoding);

        try {
            const testString = 'TEST\r\ntest';

            encoded_test = iconv.encode(testString, encoding);
            // This test is done to check if this encoding also supports
            // the ASCII charset required by the IRC protocols
            // (Avoid the use of base64 or incompatible encodings)
            if (encoded_test.toString('ascii') === testString) {
                this.encoding = encoding;
                return true;
            }
            return false;
        } catch (err) {
            return false;
        }
    }

    getAddressFamily(addr) {
        if (net.isIPv4(addr)) {
            return 4;
        }
        if (net.isIPv6(addr)) {
            return 6;
        }
    }
};
