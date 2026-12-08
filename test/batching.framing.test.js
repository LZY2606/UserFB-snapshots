'use strict';

/* globals describe, it, beforeEach, afterEach */

// End-to-end tests for server->client byte framing and nested IRCv3 batches.
// A mock TCP socket feeds raw bytes through the real net transport and Client,
// mirroring tools/replay.js, so byte chunking, line parsing, batching and event
// delivery are all exercised together.

const net = require('net');
const EventEmitter = require('events').EventEmitter;
const chai = require('chai');
const assert = chai.assert;

const { Client } = require('../src');

const STREAM = [
    ':irc.example 001 me :Welcome to the network',
    ':irc.example 376 me :End of /MOTD command.',
    // labeled-response -> chathistory -> draft/multiline, three levels deep
    ':irc.example BATCH +lr1 labeled-response',
    '@batch=lr1 :irc.example BATCH +h1 chathistory #dev',
    '@batch=h1 :alice!alice@host.example BATCH +ml1 draft/multiline #dev',
    '@batch=ml1 :alice!alice@host.example PRIVMSG #dev :line one',
    '@batch=ml1 :bob!bob@host.example PRIVMSG #dev :line two',
    '@batch=h1 BATCH -ml1',
    '@batch=h1 :carol!carol@host.example PRIVMSG #dev :after multiline',
    '@batch=lr1 :irc.example BATCH -h1',
    '@batch=lr1 :irc.example NOTICE me :end of history',
    ':irc.example BATCH -lr1',
    // an unbatched, live message
    ':dave!dave@host.example PRIVMSG #dev :live message',
    // a simple top level batch
    ':irc.example BATCH +h2 chathistory #dev',
    '@batch=h2 :erin!erin@host.example PRIVMSG #dev :batched single',
    ':irc.example BATCH -h2',
    'PING :irc.example',
].join('\r\n') + '\r\n';

function chunker(buf, mode) {
    const out = [];

    if (mode === 'whole') {
        out.push(buf);
        return out;
    }

    if (mode === 'line') {
        let start = 0;
        for (;;) {
            const nl = buf.indexOf(0x0A, start);
            if (nl === -1) {
                break;
            }
            out.push(buf.subarray(start, nl + 1));
            start = nl + 1;
        }
        if (start < buf.length) {
            out.push(buf.subarray(start));
        }
        return out;
    }

    if (mode === 'bytes:1') {
        for (let i = 0; i < buf.length; i++) {
            out.push(buf.subarray(i, i + 1));
        }
        return out;
    }

    if (mode.startsWith('rand:')) {
        let s = Number(mode.slice(5)) >>> 0 || 1;
        const rnd = () => {
            s ^= s << 13;
            s >>>= 0;
            s ^= s >>> 17;
            s ^= s << 5;
            s >>>= 0;
            return s / 4294967296;
        };
        for (let i = 0; i < buf.length;) {
            const n = 1 + Math.floor(rnd() * 8);
            out.push(buf.subarray(i, i + n));
            i += n;
        }
        return out;
    }

    throw new Error('unknown mode ' + mode);
}

function normalise(value) {
    const seen = new WeakSet();
    return JSON.stringify(value, function(key, v) {
        if (typeof v === 'function') {
            return undefined;
        }
        if (v && typeof v === 'object') {
            if (seen.has(v)) {
                return '[cycle]';
            }
            seen.add(v);
        }
        return v;
    });
}

describe('framing and nested batches', function() {
    let original_connect;
    let current_socket;

    beforeEach(function() {
        original_connect = net.connect;
        current_socket = null;
        net.connect = function() {
            const socket = new EventEmitter();
            socket.setTimeout = () => {};
            socket.destroy = () => {};
            socket.end = () => {};
            socket.write = () => true;
            current_socket = socket;
            return socket;
        };
    });

    afterEach(function() {
        net.connect = original_connect;
    });

    function run(mode) {
        const client = new Client({
            nick: 'me',
            auto_reconnect: false,
            ping_interval: 3600,
            ping_timeout: 3600,
        });
        const events = [];
        // Index of the socket 'data' callback currently being processed.
        let chunk_index = -1;
        // chunk_index at the moment each event was emitted
        const event_chunks = [];

        client.command_handler.on('all', function(name, arg) {
            events.push(name + '\t' + normalise(arg));
            event_chunks.push(chunk_index);
        });

        client.connect({ host: 'irc.example', port: 6667 });
        const socket = current_socket;
        socket.emit('connect');

        const chunks = chunker(Buffer.from(STREAM, 'utf8'), mode);
        for (chunk_index = 0; chunk_index < chunks.length; chunk_index++) {
            socket.emit('data', chunks[chunk_index]);
        }

        client.connection.clearTimers();
        return { client, events, event_chunks, chunks };
    }

    it('delivers every nested-batch message once, in order, with the parent batch', function() {
        const client = new Client({
            nick: 'me',
            auto_reconnect: false,
            ping_interval: 3600,
            ping_timeout: 3600,
        });
        const privmsgs = [];
        const notices = [];
        client.on('privmsg', function(e) {
            privmsgs.push({ message: e.message, batch: e.batch && e.batch.id });
        });
        client.on('notice', function(e) {
            notices.push({ message: e.message, batch: e.batch && e.batch.id });
        });

        client.connect({ host: 'irc.example', port: 6667 });
        const socket = current_socket;
        socket.emit('connect');
        socket.emit('data', Buffer.from(STREAM, 'utf8'));
        client.connection.clearTimers();

        assert.deepEqual(privmsgs, [
            { message: 'line one', batch: 'ml1' },
            { message: 'line two', batch: 'ml1' },
            { message: 'after multiline', batch: 'h1' },
            { message: 'live message', batch: undefined },
            { message: 'batched single', batch: 'h2' },
        ]);

        // The nested multiline messages keep pointing at their immediate
        // batch, not at the outer chathistory / labeled-response batches.
        assert.lengthOf(privmsgs.filter(p => p.batch === 'ml1'), 2);

        // The NOTICE is a direct child of the labeled-response batch and keeps
        // that outer batch id.
        assert.deepEqual(notices, [
            { message: 'end of history', batch: 'lr1' },
        ]);
    });

    it('emits the same events and args regardless of byte chunking', function() {
        const reference = run('whole').events;
        const modes = ['line', 'bytes:1', 'rand:7', 'rand:123', 'rand:99999'];

        for (const mode of modes) {
            const body = run(mode).events;
            assert.lengthOf(body, reference.length, 'event count differs for ' + mode);
            for (let i = 0; i < reference.length; i++) {
                assert.equal(body[i], reference[i], 'event #' + i + ' differs for ' + mode);
            }
        }
    });

    it('delivers unbatched lines in the data callback that brings their newline', function() {
        const result = run('bytes:1');
        const buf = Buffer.from(STREAM, 'utf8');

        // Locate the newline that terminates the unbatched "live message" line.
        const line_start = buf.indexOf(Buffer.from(':dave!dave', 'utf8'));
        const newline_index = buf.indexOf(0x0A, line_start);
        // With bytes:1 chunking, chunk i holds byte i, so the newline lands in
        // the callback whose index equals its byte offset.
        const expected_chunk = newline_index;

        const event_positions = [];
        result.events.forEach(function(raw, i) {
            const name = raw.slice(0, raw.indexOf('\t'));
            const arg = JSON.parse(raw.slice(raw.indexOf('\t') + 1));
            if (name === 'privmsg' && arg.message === 'live message') {
                event_positions.push(result.event_chunks[i]);
            }
        });

        assert.deepEqual(event_positions, [expected_chunk]);
    });

    it('delivers a whole nested group only when its outermost batch closes', function() {
        // Feed everything up to (but excluding) the final "-lr1" line first.
        const full = Buffer.from(STREAM, 'utf8');
        const outer_end = full.indexOf(Buffer.from('BATCH -lr1', 'utf8'));
        const outer_newline = full.indexOf(0x0A, outer_end);
        const close_line_start = full.lastIndexOf(0x0A, outer_end - 1) + 1;
        const head = full.subarray(0, close_line_start);

        const client = new Client({
            nick: 'me',
            auto_reconnect: false,
            ping_interval: 3600,
            ping_timeout: 3600,
        });
        const privmsgs = [];
        client.on('privmsg', function(e) {
            privmsgs.push(e.message);
        });

        client.connect({ host: 'irc.example', port: 6667 });
        const socket = current_socket;
        socket.emit('connect');

        // Byte-feed the prefix; nothing from the still-open outer batch may leak.
        for (let i = 0; i < head.length; i++) {
            socket.emit('data', head.subarray(i, i + 1));
        }
        assert.deepEqual(privmsgs, []);

        // Now feed the closing line up to (but excluding) its final newline.
        // The group must still be held back.
        const closing = full.subarray(close_line_start, outer_newline + 1);
        for (let i = 0; i < closing.length - 1; i++) {
            socket.emit('data', closing.subarray(i, i + 1));
        }
        assert.deepEqual(privmsgs, []);

        // The single byte carrying the last newline flushes the whole group,
        // synchronously inside this data callback, in stream order.
        socket.emit('data', closing.subarray(closing.length - 1));
        assert.deepEqual(privmsgs, ['line one', 'line two', 'after multiline']);
        client.connection.clearTimers();
    });
});
