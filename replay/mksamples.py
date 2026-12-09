#!/usr/bin/env python3
"""Generate the sample request streams used by replay/run.sh (deterministic)."""
import os, random, sys

PUB = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'samples')


def chunk(data, ext=b'', upper=False, bws=b''):
    h = ('%X' if upper else '%x') % len(data)
    return h.encode() + bws + ext + b'\r\n' + data + b'\r\n'


def rnd_bytes(rng, n):
    return bytes(rng.getrandbits(8) for _ in range(n))


def tail(trailers=b''):
    return b'0\r\n' + trailers + b'\r\n'


def req(path, body=None, te=True, extra=b''):
    h = b'POST ' + path + b' HTTP/1.1\r\nHost: ingest.local\r\nUser-Agent: sensor-gw/2.3\r\n' + extra
    if body is None:
        return b'GET ' + path + b' HTTP/1.1\r\nHost: ingest.local\r\n\r\n'
    if te:
        return h + b'Transfer-Encoding: chunked\r\n\r\n' + body
    return h + b'Content-Length: ' + str(len(body)).encode() + b'\r\n\r\n' + body


def gen_public():
    rng = random.Random(4242)
    os.makedirs(PUB, exist_ok=True)
    # 普通流水：几种请求混合
    body = b''.join(chunk(rnd_bytes(rng, rng.randrange(100, 9000)), b';n=1' if i % 2 else b'') for i in range(40)) + tail(b'X-Digest: abc\r\n')
    s = req(b'/healthz') + req(b'/v1/blob', body) + req(b'/v1/form', b'a=1&b=2', te=False) + req(b'/healthz')
    open(os.path.join(PUB, 'mixed.http'), 'wb').write(s)
    # 传感器网关：先逐字节刷一阵心跳，再一次性上传大块
    body = b''.join(chunk(bytes([rng.randrange(48, 58)])) for _ in range(24000)) + chunk(rnd_bytes(rng, 1500000)) + tail()
    s = req(b'/v1/telemetry', body) + req(b'/healthz')
    open(os.path.join(PUB, 'telemetry.http'), 'wb').write(s)
    # 一段几乎全是分块开销的正文
    body = b''.join(chunk(b'.', b';seq=' + str(i % 10).encode()) for i in range(200000)) + tail()
    s = req(b'/v1/upload', body) + req(b'/healthz')
    open(os.path.join(PUB, 'overhead.http'), 'wb').write(s)


if __name__ == '__main__':
    gen_public()
