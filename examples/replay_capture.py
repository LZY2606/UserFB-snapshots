"""
Replay a recorded inbound STOMP byte stream through the client receive path.

The same bytes are fed to a transport the way different networks hand them over
(one big read, MSS-sized segments, small TLS/proxy reads), and the listener
callbacks are counted. A healthy client reports the same messages for every
read pattern.

    python3 examples/replay_capture.py
"""
import os
import sys
import time
import types

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
try:
    import websocket  # noqa: F401  (only needed by the websocket adapter)
except ImportError:
    sys.modules["websocket"] = types.ModuleType("websocket")

import stomp.transport


def recorded_session():
    """A short session as recorded from a broker: messages, receipts, keep-alives."""
    out = [b"CONNECTED\nversion:1.2\nheart-beat:1000,1000\nserver:example/1.0\n\n\x00\n"]
    for i in range(1, 9):
        body = b'{"order": %d, "status": "ok"}' % i
        out.append(b"MESSAGE\ndestination:/queue/orders\nmessage-id:%d\nsubscription:0\n"
                   b"content-length:%d\n\n%s\x00\n" % (i, len(body), body))
        if i % 3 == 0:
            out.append(b"\n")
        if i == 5:
            out.append(b"RECEIPT\nreceipt-id:sub-5\n\n\x00\n")
    return b"".join(out)


class Replay(stomp.transport.BaseTransport):
    def __init__(self, chunks):
        stomp.transport.BaseTransport.__init__(self, auto_decode=False)
        self.chunks = list(chunks)

    def receive(self):
        if not self.chunks:
            return b""
        return self.chunks.pop(0)


class Counter(object):
    def __init__(self):
        self.messages = 0
        self.receipts = 0
        self.heartbeats = 0
        self.bytes = 0

    def on_message(self, frame):
        self.messages += 1
        self.bytes += len(frame.body)

    def on_receipt(self, frame):
        self.receipts += 1

    def on_heartbeat(self):
        self.heartbeats += 1


def replay(chunks):
    t = Replay(chunks)
    c = Counter()
    t.set_listener("count", c)
    t.override_threading(lambda fn: fn())
    t.start()
    return c


def cut(data, size):
    return [data[i:i + size] for i in range(0, len(data), size)]


def as_captured(data):
    """Per-recv() segments seen in the capture: the broker flushes after every frame."""
    out, start = [], 0
    while True:
        i = data.find(b"\x00", start)
        if i < 0:
            break
        out.append(data[start:i + 1])
        start = i + 1
    if start < len(data):
        out.append(data[start:])
    return out


def main():
    data = recorded_session()
    print("recorded session: %d bytes" % len(data))
    for label, chunks in (("single read", [data]),
                          ("as captured", as_captured(data)),
                          ("1448-byte segments", cut(data, 1448)),
                          ("64-byte reads", cut(data, 64)),
                          ("57-byte reads", cut(data, 57))):
        c = replay(chunks)
        print("  %-20s messages=%d receipts=%d heartbeats=%d" % (label, c.messages, c.receipts, c.heartbeats))

    for mib in (2, 4, 8, 16):
        size = mib << 20
        blob = bytes(range(256)) * (size // 256)
        big = (b"CONNECTED\nversion:1.2\n\n\x00\n"
               b"MESSAGE\ndestination:/queue/blobs\nmessage-id:b1\nsubscription:0\ncontent-length:%d\n\n" % size
               + blob + b"\x00\n")
        t0 = time.process_time()
        c = replay(cut(big, 16384))
        print("  %2d MiB binary message, 16 KiB reads: messages=%d body=%d bytes cpu=%.3fs"
              % (mib, c.messages, c.bytes, time.process_time() - t0))


if __name__ == "__main__":
    main()
