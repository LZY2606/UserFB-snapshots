#!/usr/bin/env python3
"""Write a synthetic service-config stream of roughly N MiB.

    gen-config-stream.py <out.yaml> <MiB> [seed]

Mixes the shapes our config pipeline actually sees: service blocks with
URLs, host:port pairs, times and flow collections, plus Chinese/emoji
keys and values, multi-line plain scalars and quoted strings.
"""
import random
import sys

CJK = "配置服务端口时间节点集群缓存数据库队列告警阈值副本延迟重试日志采样窗口超时证书镜像版本标签注释"
EMO = ["😀", "🚀", "𝔘", "🀄", "𠜎", "✅"]


def word(r, n):
    return "".join(r.choice(CJK) for _ in range(n))


def service(r, i):
    name = f"svc-{i:04d}"
    return (
        f"- name: {name}\n"
        f"  image: registry.example.com:5000/team/{name}:v{r.randint(1,9)}.{r.randint(0,20)}\n"
        f"  ports: [\"{r.randint(1000,9999)}:80\", {r.randint(1,65535)}]\n"
        f"  url: http://{name}.internal:{r.randint(1000,9999)}/path/a:b\n"
        f"  schedule: {r.randint(0,23):02d}:{r.randint(0,59):02d}:00\n"
        f"  env: {{MODE: prod, LEVEL: {r.choice(['debug','info','warn'])}, key:val: x}}\n"
        f"  labels:\n"
        f"    app: {name}\n"
        f"    tier: {r.choice(['web','db','cache'])}   # comment: here\n"
        f"  note: plain text that keeps\n"
        f"    going on a second line and a:b third\n"
        f"  args: [--port=8080, \"--name={name}\", 'single:quote']\n"
    )


def localized(r, i):
    e = r.choice(EMO)
    return (
        f"{word(r,3)}{i}: {word(r,r.randint(2,9))}{e}{word(r,2)}\n"
        f"{word(r,2)}:\n"
        f"  - {word(r,4)}:{word(r,3)} {word(r,2)}\n"
        f"  - 时间:{r.randint(0,23):02d}:{r.randint(0,59):02d} {e}\n"
        f"  - {{{word(r,2)}: {word(r,3)}, {word(r,2)}:{word(r,2)}: {e}}}\n"
        f"  - [{word(r,2)}, {e}{word(r,1)}, {word(r,3)}:x]\n"
        f"{word(r,4)}: {word(r,5)}\n"
        f"  {word(r,6)}{e}\n"
        f"\n"
        f"  {word(r,3)}：全角冒号{e}\n"
        f"{word(r,2)}{e}: \"{word(r,3)}\\u00e9{e}\"  # {word(r,4)}\n"
        f"{word(r,3)}: {word(r,2)}\u0085  {word(r,2)}\u2028  {word(r,2)}\n"
    )


def main():
    out, mib = sys.argv[1], int(sys.argv[2])
    r = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 7)
    with open(out, "w", encoding="utf-8") as f:
        n = i = 0
        while n < mib * 1024 * 1024:
            s = f"group{i}:\n" + service(r, i) + localized(r, i)
            f.write(s)
            n += len(s.encode())
            i += 1


if __name__ == "__main__":
    main()
