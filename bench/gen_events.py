#!/usr/bin/env python3
"""Generate a deterministic batch of gateway events as one JSON array.

usage: gen_events.py OUT.json [--n N] [--seed S] [--big-every K]
"""
import argparse
import base64
import json
import random

PATHS = ["/api/v2/orders", "/api/v2/orders/{id}/items", "/static/js/app.min.js",
         "/healthz", "/api/v1/users/{id}/profile", "/search?q={q}&page={p}",
         "/upload/chunk/{id}", "/metrics", "/api/v2/cart/{id}/checkout"]
AGENTS = ["Mozilla/5.0 (Macintosh; Intel Mac OS X 14_5) AppleWebKit/605.1.15",
          "curl/8.6.0", "okhttp/4.12.0", "Go-http-client/2.0",
          "Mozilla/5.0 (Linux; Android 14; Pixel 8) Chrome/126.0 Mobile"]
WORDS = ["timeout", "retry", "upstream", "cache", "miss", "hit", "shard",
         "replica", "lag", "quota", "throttle", "region", "edge", "warm"]
CJK = "支付订单库存超时重试缓存命中分片副本延迟配额区域边缘预热网关日志"
EMOJI = ["\U0001F680", "\U0001F525", "✅", "⚠️", "\U0001F4E6"]
FRAMES = ["at com.acme.gw.Router.dispatch(Router.java:{n})",
          "at io.netty.channel.AbstractChannelHandlerContext.invokeChannelRead(\"ctx\":{n})",
          "File \"/srv/app/handlers/{w}.py\", line {n}, in handle\n\traise Upstream{W}Error('{w} failed')",
          "  #{n} 0x7f3a{n:04x} in {w}_worker () at src/{w}.c:{n}"]


def words(r, k):
    return " ".join(r.choice(WORDS) for _ in range(k))


def stack(r, size):
    out = []
    total = 0
    while total < size:
        f = r.choice(FRAMES)
        w = r.choice(WORDS)
        s = f.format(n=r.randint(1, 9999), w=w, W=w.capitalize())
        if r.random() < 0.05:
            s += " → " + "".join(r.choice(CJK) for _ in range(6))
        out.append(s)
        total += len(s) + 1
    return "\n".join(out)


def event(r, i, big):
    kind = r.choices(["access", "trace", "i18n", "metrics"], [50, 20, 15, 15])[0]
    path = r.choice(PATHS).format(id=r.randint(1, 10**9), q=words(r, 2).replace(" ", "+"),
                                  p=r.randint(1, 40))
    ev = {
        "id": "%016x" % r.getrandbits(64),
        "ts": 1733700000000 + i * 37 + r.randint(0, 36),
        "kind": kind,
        "host": "gw-%02d.%s.internal" % (r.randint(1, 48), r.choice(["sha", "bj", "sz", "hk"])),
        "req": {"method": r.choice(["GET", "POST", "PUT", "DELETE"]), "path": path,
                "status": r.choice([200, 200, 200, 201, 204, 301, 404, 429, 500, 503]),
                "latency_ms": round(r.lognormvariate(2.5, 1.0), r.randint(0, 6)),
                "bytes": r.randint(0, 2**31), "ua": r.choice(AGENTS)},
        "tags": [r.choice(WORDS) for _ in range(r.randint(0, 6))],
        "ok": r.random() < 0.9,
        "trace_parent": None if r.random() < 0.3 else "00-%032x-%016x-01" % (r.getrandbits(128), r.getrandbits(64)),
    }
    if r.random() < 0.5:
        ev["debug"] = {"thread": r.randint(1, 512), "note": words(r, r.randint(3, 20)),
                       "flags": [r.random() < 0.5 for _ in range(r.randint(1, 8))]}
    if kind == "trace":
        ev["error"] = {"type": "Upstream%sError" % r.choice(WORDS).capitalize(),
                       "message": "\"%s\" failed: %s" % (r.choice(WORDS), words(r, 6)),
                       "stack": stack(r, big if big else r.randint(300, 6000))}
    elif kind == "i18n":
        ev["msg"] = "".join(r.choice(CJK) for _ in range(r.randint(8, 120)))
        ev["emoji"] = "".join(r.choice(EMOJI) for _ in range(r.randint(1, 5)))
        if big:
            ev["attachment"] = base64.b64encode(r.randbytes(big * 3 // 4)).decode()
    elif kind == "metrics":
        ev["series"] = [round(r.uniform(-1e3, 1e3), r.randint(0, 9)) for _ in range(r.randint(20, 240))]
        ev["counters"] = {"c%03d" % k: r.randint(-2**63, 2**64 - 1) for k in range(r.randint(2, 30))}
        ev["ratio"] = r.choice([0.1, 1e-300, 5e-324, 1.7976931348623157e308, 123456789.125, -0.0])
        if big:
            ev["dump"] = stack(r, big)
    else:
        ev["referer"] = "https://shop.example.com/" + words(r, 3).replace(" ", "/") + "/?utm=" + r.choice(WORDS)
        if big:
            ev["body"] = base64.b64encode(r.randbytes(big * 3 // 4)).decode()
    return ev


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--n", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--big-every", type=int, default=400)
    ap.add_argument("--big-min", type=int, default=60000)
    ap.add_argument("--big-max", type=int, default=600000)
    ap.add_argument("--nonfinite", type=float, default=0.01)
    a = ap.parse_args()
    r = random.Random(a.seed)
    evs = []
    for i in range(a.n):
        big = r.randint(a.big_min, a.big_max) if a.big_every and r.randrange(a.big_every) == 0 else 0
        ev = event(r, i, big)
        if r.random() < a.nonfinite:
            ev["req"]["latency_ms"] = r.choice([float("inf"), float("-inf"), float("nan")])
        evs.append(ev)
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(evs, f, ensure_ascii=False, separators=(",", ":"))


if __name__ == "__main__":
    main()
