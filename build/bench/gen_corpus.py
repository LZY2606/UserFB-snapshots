#!/usr/bin/env python3
"""Generate a small adversarial corpus for exhaustive writer-flag diffing.
Writes raw bytes so invalid UTF-8 sequences can be embedded in strings."""
import json, sys, os

out = sys.argv[1]
parts = []

def add(obj_bytes):
    parts.append(obj_bytes)

# 1. string with every C0 control + quote/backslash/slash
ctrl = "".join(chr(c) for c in range(0x20))  # includes controls and space
s = ctrl + '"\\/' + "A" * 50
add(json.dumps({"name": "controls", "s": s}, ensure_ascii=False).encode("utf-8"))

# 2. unicode planes
add(json.dumps({"name": "unicode", "a": "é", "b": "支付订单", "c": "🚀✅⚠️",
                "mix": "x" * 100 + "中" * 200 + "😀" * 100}, ensure_ascii=False).encode("utf-8"))

# 3. expansion-heavy: 2000 NUL controls (=> \u0000 x6 under ESCAPE_UNICODE? controls always \u)
add(json.dumps({"name": "nulrun", "s": "\x00" * 2000, "tabnl": "\t\n\r\b\f" * 100},
               ensure_ascii=False).encode("utf-8"))

# 4. numbers edge
add(b'{"name":"nums","i64max":9223372036854775807,"u64":18446744073709551615,'
    b'"big":123456789012345678901234567890,"f1":1e-300,"f2":5e-324,'
    b'"f3":1.7976931348623157e308,"f4":-0.0,"f5":123456789.125,'
    b'"f6":0.10000000000000001,"f7":1e100,"f8":-1.23456789e-40}')

# 5. non-finite literals
add(b'{"name":"nonfinite","a":Infinity,"b":-Infinity,"c":NaN,"d":[1,NaN,2]}')

# 6. empty containers / strings
add(b'{"name":"empty","s":"","a":[],"o":{},"z":null,"t":true,"f":false}')

# 7. deep nesting (300 levels)
depth = 300
deep = b'{"name":"deep","v":' + b'[' * depth + b'{"k":"v"}' + b']' * depth + b'}'
add(deep)

# 8. long ascii with occasional escapes (~120KB)
longs = ("stack frame line %d at /srv/app/handlers/worker.py\n\traise Error('x')\t" % 7) * 2000
add(json.dumps({"name": "longascii", "stack": longs}, ensure_ascii=False).encode("utf-8"))

# 9. invalid UTF-8 raw bytes inside a string (0xFF, truncated 3-byte, lone continuation)
bad = b'{"name":"badutf","s":"before-\xff\xfe-after-\xe4\xb8-trunc-\xed\xa0\x80-surrogate"}'
add(bad)
bad2 = b'{"name":"badutf2","s":"\x80\xbf\xc0\x80\xf4\x90\x80\x80"}'  # lone cont, overlong, >U+10FFFF
add(bad2)

# 10. representative normal-ish event with req/error/tags/debug shape
ev = {
    "id": "0123456789abcdef", "ts": 1733700000123, "kind": "trace",
    "host": "gw-07.sha.internal",
    "req": {"method": "POST", "path": "/api/v2/orders/123/items?q=timeout+retry&page=3",
            "status": 500, "latency_ms": 123.456789, "bytes": 123456,
            "ua": "Mozilla/5.0 (Macintosh; Intel Mac OS X 14_5) AppleWebKit/605.1.15"},
    "tags": ["timeout", "retry", "shard"], "ok": False,
    "trace_parent": "00-0123456789abcdef0123456789abcdef-fedcba9876543210-01",
    "debug": {"thread": 42, "note": "cache miss shard replica lag", "flags": [True, False, True]},
    "error": {"type": "UpstreamTimeoutError",
              "message": "\"timeout\" failed: retry upstream cache",
              "stack": "at com.acme.Router.dispatch(Router.java:42)\n" * 20 +
                       "  #7 0x7f3a002a in worker () at src/cache.c:99\n"},
}
add(json.dumps(ev, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))

# 11. i18n + emoji
add(json.dumps({"name": "i18n", "msg": "支付订单库存超时重试缓存命中" * 20,
                "emoji": "🚀🔥✅⚠️📦" * 20,
                "attachment": "A" * 5000}, ensure_ascii=False).encode("utf-8"))

# 12. metrics with many numbers
add(json.dumps({"name": "metrics", "series": [round(-1000 + i * 0.7, 3) for i in range(240)],
                "counters": {"c%03d" % k: (k * 1234567) & ((1 << 64) - 1) for k in range(30)},
                "ratio": 5e-324}, ensure_ascii=False).encode("utf-8"))

with open(out, "wb") as f:
    f.write(b"[\n")
    f.write(b",\n".join(parts))
    f.write(b"\n]\n")
print("wrote", out, os.path.getsize(out), "bytes,", len(parts), "events")
