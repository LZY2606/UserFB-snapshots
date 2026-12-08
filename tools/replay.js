'use strict';

// Replays a recorded server->client IRC byte stream into a Client through the
// regular TCP transport (socket mocked) and compares what comes out when the
// same bytes arrive in different chunk sizes.
//
//   node tools/replay.js [capture.irc] [--dump MODE] [--bench]
//
// MODE: whole | line | bytes:N | rand:MIN-MAX[:SEED]

const fs = require('fs');
const path = require('path');
const net = require('net');
const EventEmitter = require('events').EventEmitter;
const util = require('util');

const say = (...a) => fs.writeSync(1, util.format(...a) + '\n');

const args = process.argv.slice(2);
const capturePath = args.find(a => !a.startsWith('--') && !/^(whole|line|bytes:|rand:)/.test(a)) ||
    path.join(__dirname, 'captures', 'dev-session.irc');
const dumpMode = args.includes('--dump') ? args[args.indexOf('--dump') + 1] : null;
const bench = args.includes('--bench');

let currentSocket = null;
net.connect = function() {
    const socket = new EventEmitter();
    socket.setTimeout = () => {};
    socket.destroy = () => {};
    socket.end = () => {};
    socket.write = (data, cb) => { if (cb) { process.nextTick(cb); } return true; };
    currentSocket = socket;
    return socket;
};

const { Client } = require('../src');

function chunker(buf, mode) {
    const out = [];
    if (mode === 'whole') {
        out.push(buf);
    } else if (mode === 'line') {
        let start = 0;
        for (;;) {
            const nl = buf.indexOf(0x0A, start);
            if (nl === -1) { break; }
            out.push(buf.subarray(start, nl + 1));
            start = nl + 1;
        }
        if (start < buf.length) { out.push(buf.subarray(start)); }
    } else if (mode.startsWith('bytes:')) {
        const n = Number(mode.slice(6));
        for (let i = 0; i < buf.length; i += n) { out.push(buf.subarray(i, i + n)); }
    } else if (mode.startsWith('rand:')) {
        const [range, seedStr] = mode.slice(5).split(':');
        const [lo, hi] = range.split('-').map(Number);
        let s = Number(seedStr || 1) >>> 0 || 1;
        const rnd = () => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s / 4294967296; };
        for (let i = 0; i < buf.length;) {
            const n = lo + Math.floor(rnd() * (hi - lo + 1));
            out.push(buf.subarray(i, i + n));
            i += n;
        }
    } else {
        throw new Error('unknown mode ' + mode);
    }
    return out;
}

function normalise(value) {
    const seen = new WeakSet();
    return JSON.stringify(value, function(key, v) {
        if (key === 'commands' && Array.isArray(v)) { return v.length; }
        if (typeof v === 'function') { return undefined; }
        if (v && typeof v === 'object') {
            if (seen.has(v)) { return '[cycle]'; }
            seen.add(v);
        }
        return v;
    });
}

function run(buf, mode, record) {
    const client = new Client({ nick: 'me', auto_reconnect: false, ping_interval: 3600, ping_timeout: 3600 });
    const log = [];
    let chunkIndex = -1;
    if (record) {
        client.command_handler.on('all', function(name, arg) {
            log.push(chunkIndex + '\t' + name + '\t' + normalise(arg));
        });
    }
    client.connect({ host: 'irc.example', port: 6667 });
    const socket = currentSocket;
    socket.emit('connect');
    const chunks = chunker(buf, mode);
    const t0 = process.hrtime.bigint();
    for (chunkIndex = 0; chunkIndex < chunks.length; chunkIndex++) {
        socket.emit('data', chunks[chunkIndex]);
    }
    const ms = Number(process.hrtime.bigint() - t0) / 1e6;
    client.connection.clearTimers();
    return { log, ms, chunks: chunks.length };
}

const buf = fs.readFileSync(capturePath);

if (dumpMode) {
    const r = run(buf, dumpMode, true);
    fs.writeSync(1, r.log.join('\n') + '\n');
    process.exit(0);
}

const text = buf.toString('utf8');
const msgLines = text.split('\n').filter(l => / (PRIVMSG|NOTICE) #/.test(l)).length;
const modes = ['whole', 'line', 'bytes:1', 'rand:1-32:7'];
let ref = null;
say('capture: %s (%d bytes, %d PRIVMSG/NOTICE lines to channels)', path.basename(capturePath), buf.length, msgLines);
for (const mode of modes) {
    const r = run(buf, mode, true);
    const body = r.log.map(l => l.slice(l.indexOf('\t') + 1));
    const delivered = body.filter(l => /^message\t/.test(l) && /"target":"#/.test(l)).length;
    let note = '';
    if (!ref) {
        ref = body;
    } else {
        let i = 0;
        while (i < ref.length && i < body.length && ref[i] === body[i]) { i++; }
        note = (i === ref.length && i === body.length) ? 'same as whole' : 'differs from whole at event #' + i;
    }
    say('%s\tevents=%d\tchannel messages delivered=%d/%d\t%s', mode.padEnd(12), body.length, delivered, msgLines, note);
}

if (bench) {
    const big = Buffer.concat(Array.from({ length: 20 }, () => buf));
    for (const mode of ['whole', 'rand:1-8:7']) {
        run(big, mode, false);
        const times = [1, 2, 3].map(() => run(big, mode, false).ms);
        times.sort((a, b) => a - b);
        say('bench %s\t%s MB/s', mode.padEnd(12), (big.length / 1048576 / (times[1] / 1000)).toFixed(2));
    }
}
process.exit(0);
