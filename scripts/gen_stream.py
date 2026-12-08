#!/usr/bin/env python3
"""Generate an AWS event-stream recording (application/vnd.amazon.eventstream).

Messages look like what streaming APIs return: ':message-type' / ':event-type' /
':content-type' string headers, some typed metadata headers, and JSON or binary payloads.
"""
import argparse
import json
import random
import struct
import zlib

T_TRUE, T_FALSE, T_BYTE, T_INT16, T_INT32, T_INT64, T_BYTES, T_STRING, T_TS, T_UUID = range(10)


def enc_header(name, typ, value=None):
    nb = name.encode()
    out = bytes([len(nb)]) + nb + bytes([typ])
    if typ in (T_TRUE, T_FALSE):
        return out
    if typ == T_BYTE:
        return out + struct.pack(">b", value)
    if typ == T_INT16:
        return out + struct.pack(">h", value)
    if typ == T_INT32:
        return out + struct.pack(">i", value)
    if typ in (T_INT64, T_TS):
        return out + struct.pack(">q", value)
    if typ == T_UUID:
        return out + value
    raw = value.encode() if isinstance(value, str) else value
    return out + struct.pack(">H", len(raw)) + raw


def enc_message(headers, payload):
    hb = b"".join(enc_header(*h) for h in headers)
    total = 12 + len(hb) + len(payload) + 4
    prelude = struct.pack(">II", total, len(hb))
    prelude += struct.pack(">I", zlib.crc32(prelude))
    body = prelude + hb + payload
    return body + struct.pack(">I", zlib.crc32(body))


def make_message(rng, i, payload_kib):
    headers = [
        (":message-type", T_STRING, "event"),
        (":event-type", T_STRING, rng.choice(["chunk", "TranscriptEvent", "Records", "Stats"])),
        (":content-type", T_STRING, rng.choice(["application/json", "application/octet-stream"])),
    ]
    if rng.random() < 0.5:
        headers.append(("x-amzn-seq", T_INT32, i))
    if rng.random() < 0.3:
        headers.append(("x-amzn-ts", T_TS, 1700000000000 + i * 37))
    if rng.random() < 0.2:
        headers.append(("x-amzn-final", T_TRUE if rng.random() < 0.5 else T_FALSE, None))
    if payload_kib:
        payload = rng.randbytes(payload_kib * 1024)
    else:
        text = " ".join(rng.choice(["hello", "world", "stream", "token", "chunk"]) for _ in range(rng.randint(3, 60)))
        payload = json.dumps({"index": i, "bytes": text}).encode()
    return enc_message(headers, payload)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--messages", type=int, default=20)
    ap.add_argument("--payload-kib", type=int, default=0, help="binary payload size per message (0 = small JSON)")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    with open(a.out, "wb") as f:
        for i in range(a.messages):
            f.write(make_message(rng, i, a.payload_kib))


if __name__ == "__main__":
    main()
