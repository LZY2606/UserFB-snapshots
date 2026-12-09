#!/usr/bin/env python3
"""Crash/restart checker and replay benchmark for beanstalkd's binlog.

  bstest.py crash --bin ./beanstalkd [--trials 20] [--seed 1] [--ops 600] [--size 8192]
      Runs a scripted client workload (put / reserve-job+bury / kick-job /
      reserve-job+release with delay / delete), kills the server at a random
      binlog write or binlog unlink via tools/crashinj.dylib, restarts it on the
      same -b directory and compares every job with what the client had been
      told.  Acknowledged jobs must come back with the same body and state,
      acknowledged deletes must stay deleted.  The single request that was in
      flight at the crash may land either way.

  bstest.py bench --bin ./beanstalkd [--jobs 40000] [--tubes 30] [--runs 5]
      Builds a binlog with the same binary, then measures the CPU time
      (user+sys, from getrusage of the child) the server spends from exec until
      it answers its first `stats` with all jobs loaded.
"""
import argparse, json, os, random, shutil, signal, socket, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def build_shim(out_dir):
    src = os.path.join(HERE, "crashinj.c")
    lib = os.path.join(out_dir, "crashinj.dylib")
    subprocess.check_call(["cc", "-O1", "-dynamiclib", "-o", lib, src])
    return lib


class Server:
    def __init__(self, binpath, wdir, size, env=None, stderr=None):
        self.port = free_port()
        e = dict(os.environ)
        if env:
            e.update(env)
        self.p = subprocess.Popen([binpath, "-l", "127.0.0.1", "-p", str(self.port), "-b", wdir,
                                   "-s", str(size), "-F"],
                                  env=e, stdout=subprocess.DEVNULL, stderr=stderr or subprocess.DEVNULL)
        self.rusage = None

    def connect(self, timeout=20.0):
        t0 = time.time()
        while True:
            if self.p.poll() is not None:
                raise RuntimeError("server exited with %s before accepting connections" % self.p.returncode)
            try:
                return Client(socket.create_connection(("127.0.0.1", self.port)))
            except OSError:
                if time.time() - t0 > timeout:
                    raise RuntimeError("server did not come up")
                time.sleep(0.002)

    def kill(self):
        if self.p.poll() is None:
            try:
                os.kill(self.p.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        try:
            _, status, ru = os.wait4(self.p.pid, 0)
            self.rusage = ru
        except ChildProcessError:
            pass
        self.p.returncode = -9


class Dead(Exception):
    pass


class Weird(Exception):
    pass


class Client:
    def __init__(self, sock):
        self.s = sock
        self.f = sock.makefile("rb")

    def send(self, data):
        try:
            self.s.sendall(data)
        except OSError:
            raise Dead()

    def line(self):
        try:
            l = self.f.readline()
        except OSError:
            raise Dead()
        if not l.endswith(b"\r\n"):
            raise Dead()
        return l[:-2]

    def data(self, n):
        try:
            b = self.f.read(n + 2)
        except OSError:
            raise Dead()
        if len(b) != n + 2:
            raise Dead()
        return b[:-2]

    def cmd(self, c, body=None):
        self.send(c + b"\r\n" + (body + b"\r\n" if body is not None else b""))
        return self.line()

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass

    # inspection helpers
    def job(self, jid):
        l = self.cmd(b"stats-job %d" % jid)
        if l == b"NOT_FOUND":
            return None
        if not l.startswith(b"OK "):
            raise RuntimeError("stats-job %d: %r" % (jid, l))
        y = self.data(int(l.split()[1]))
        st = None
        for row in y.split(b"\n"):
            if row.startswith(b"state: "):
                st = row[7:].decode()
        l = self.cmd(b"peek %d" % jid)
        if l == b"NOT_FOUND":
            return None
        if not l.startswith(b"FOUND "):
            raise RuntimeError("peek %d: %r" % (jid, l))
        body = self.data(int(l.split()[2]))
        return st, body

    def stats(self):
        l = self.cmd(b"stats")
        y = self.data(int(l.split()[1]))
        d = {}
        for row in y.split(b"\n"):
            if b": " in row:
                k, v = row.split(b": ", 1)
                d[k.decode()] = v.decode()
        return d


class Model:
    """What the client has been told."""

    def __init__(self):
        self.jobs = {}       # id -> [state, body, tube]
        self.deleted = set()
        self.maxid = 0
        self.inflight = None  # (kind, id or None, payload)

    def alive(self, states=None):
        return [j for j, v in self.jobs.items() if states is None or v[0] in states]


def run_ops(cli, model, rng, nops, ntubes):
    """Run up to nops ops; returns number completed. Raises Dead on crash."""
    done = 0
    cur_tube = None
    while done < nops:
        alive = model.alive()
        r = rng.random()
        if len(alive) > 40:
            r = 0.25 + 0.75 * r
        if not alive or r < 0.42:
            tube = b"t%d" % rng.randrange(ntubes)
            if tube != cur_tube:
                l = cli.cmd(b"use " + tube)
                if not l.startswith(b"USING"):
                    raise Weird("use: %r" % l)
                cur_tube = tube
            n = rng.choice((rng.randrange(1, 40), rng.randrange(40, 400), rng.randrange(400, 1500)))
            body = bytes(rng.getrandbits(8) for _ in range(n))
            pri = rng.randrange(0, 2 ** 31)
            model.inflight = ("put", None, body)
            l = cli.cmd(b"put %d 0 120 %d" % (pri, len(body)), body)
            if not l.startswith(b"INSERTED "):
                raise Weird("put: %r" % l)
            jid = int(l.split()[1])
            model.jobs[jid] = ["ready", body, tube]
            model.deleted.discard(jid)
            model.maxid = max(model.maxid, jid)
        elif r < 0.64:
            # deletes favour recent jobs so that old binlog files keep a few live jobs
            srt = sorted(alive)
            if rng.random() < 0.8:
                jid = rng.choice(srt[-12:])
            else:
                jid = rng.choice(srt)
            model.inflight = ("delete", jid, None)
            l = cli.cmd(b"delete %d" % jid)
            if l != b"DELETED":
                raise Weird("delete %d: %r" % (jid, l))
            del model.jobs[jid]
            model.deleted.add(jid)
        elif r < 0.78:
            ready = model.alive(("ready",))
            if not ready:
                continue
            jid = rng.choice(ready)
            l = cli.cmd(b"reserve-job %d" % jid)
            if not l.startswith(b"RESERVED"):
                raise Weird("reserve-job %d: %r" % (jid, l))
            cli.data(int(l.split()[2]))
            model.inflight = ("bury", jid, None)
            l = cli.cmd(b"bury %d %d" % (jid, rng.randrange(0, 1000)))
            if l != b"BURIED":
                raise Weird("bury %d: %r" % (jid, l))
            model.jobs[jid][0] = "buried"
        elif r < 0.90:
            cand = model.alive(("buried", "delayed"))
            if not cand:
                continue
            jid = rng.choice(cand)
            model.inflight = ("kick", jid, None)
            l = cli.cmd(b"kick-job %d" % jid)
            if l != b"KICKED":
                raise Weird("kick-job %d: %r" % (jid, l))
            model.jobs[jid][0] = "ready"
        else:
            ready = model.alive(("ready",))
            if not ready:
                continue
            jid = rng.choice(ready)
            l = cli.cmd(b"reserve-job %d" % jid)
            if not l.startswith(b"RESERVED"):
                raise Weird("reserve-job %d: %r" % (jid, l))
            cli.data(int(l.split()[2]))
            model.inflight = ("release", jid, None)
            l = cli.cmd(b"release %d %d %d" % (jid, rng.randrange(0, 1000), 3600))
            if l != b"RELEASED":
                raise Weird("release %d: %r" % (jid, l))
            model.jobs[jid][0] = "delayed"
        model.inflight = None
        done += 1
    return done


NEWSTATE = {"bury": "buried", "kick": "ready", "release": "delayed"}


def check(cli, model):
    """Compare the restarted server with the model. Returns list of problems."""
    probs = []
    inf = model.inflight
    seen_unknown = []
    for jid in range(1, model.maxid + 8):
        got = cli.job(jid)
        exp = model.jobs.get(jid)
        if exp is None:
            if got is None:
                continue
            if inf and inf[0] == "put" and got[1] == inf[2] and got[0] == "ready" and jid > model.maxid \
                    and not seen_unknown:
                seen_unknown.append(jid)
                continue
            if inf and inf[0] == "delete" and inf[1] == jid:
                # in-flight delete may not have reached the log; job keeps its old body
                continue
            what = "resurrected after acknowledged delete" if jid in model.deleted else "appeared without an acknowledged put"
            probs.append("job %d %s (state=%s, %d body bytes)" % (jid, what, got[0], len(got[1])))
            continue
        allowed = {exp[0]}
        if inf and inf[1] == jid:
            if inf[0] == "delete":
                allowed.add(None)
                if got is None:
                    continue
            else:
                allowed.add(NEWSTATE[inf[0]])
                allowed.add("ready")  # job was reserved by the dead client before the update
        if got is None:
            probs.append("job %d lost (acknowledged, expected state %s)" % (jid, exp[0]))
            continue
        if got[1] != exp[1]:
            probs.append("job %d body differs (%d bytes expected, %d bytes back)" % (jid, len(exp[1]), len(got[1])))
        if got[0] not in allowed:
            probs.append("job %d state %s, expected %s" % (jid, got[0], "/".join(sorted(s for s in allowed if s))))
    if seen_unknown:
        jid = seen_unknown[0]
        model.jobs[jid] = ["ready", inf[2], None]
        model.maxid = max(model.maxid, jid)
    elif inf and inf[0] == "delete" and inf[1] in model.jobs:
        got = cli.job(inf[1])
        if got is None:
            del model.jobs[inf[1]]
            model.deleted.add(inf[1])
    if probs:
        # follow what the server now holds so later rounds report only new damage
        for jid in range(1, model.maxid + 8):
            got = cli.job(jid)
            if got is None:
                model.jobs.pop(jid, None)
            else:
                model.jobs[jid] = [got[0], got[1], None]
                model.deleted.discard(jid)
                model.maxid = max(model.maxid, jid)
    elif inf and inf[0] in NEWSTATE and inf[1] in model.jobs:
        got = cli.job(inf[1])
        if got is not None:
            model.jobs[inf[1]][0] = got[0]
    model.inflight = None
    return probs


def one_trial(binpath, shim, seed, ops, size, ntubes, rounds, est_writes, est_unlinks, log_dir=None):
    rng = random.Random(seed)
    wrng = random.Random(seed * 7919 + 1)
    wdir = tempfile.mkdtemp(prefix="bst-")
    model = Model()
    probs = []
    crashes = []
    try:
        for rnd in range(rounds + 1):
            env = {}
            last = rnd == rounds
            if not last:
                env["DYLD_INSERT_LIBRARIES"] = shim
                if est_unlinks > 0 and wrng.random() < 0.25:
                    env["CRASHINJ_AT_UNLINK"] = str(wrng.randint(1, est_unlinks))
                else:
                    env["CRASHINJ_AT_WRITE"] = str(wrng.randint(1, max(1, est_writes)))
                    env["CRASHINJ_FRAC"] = "%.4f" % wrng.random()
            srv = Server(binpath, wdir, size, env)
            try:
                cli = srv.connect()
            except RuntimeError as e:
                srv.kill()
                if not last and "-9" in str(e):
                    crashes.append("startup")  # injected crash hit the startup path
                    continue
                probs.append("round %d: server did not start: %s" % (rnd, e))
                break
            try:
                if rnd > 0:
                    p = check(cli, model)
                    probs.extend("after crash %d: %s" % (rnd, x) for x in p)
                if last:
                    # the restarted server must keep accepting writes
                    body = b"after-%d" % seed
                    cli.cmd(b"use post")
                    l = cli.cmd(b"put 5 0 10 %d" % len(body), body)
                    if not l.startswith(b"INSERTED"):
                        probs.append("put after recovery failed: %r" % l)
                    break
                try:
                    run_ops(cli, model, rng, ops, ntubes)
                    crashes.append("none")
                except Weird as e:
                    probs.append("round %d: unexpected reply %s" % (rnd, e))
                    break
                except Dead:
                    crashes.append(env.get("CRASHINJ_AT_WRITE") and "write#%s@%s" % (env["CRASHINJ_AT_WRITE"], env["CRASHINJ_FRAC"]) or "unlink#%s" % env.get("CRASHINJ_AT_UNLINK"))
            except Dead:
                if not last and srv.p.poll() == -9:
                    crashes.append("startup")
                    continue
                probs.append("round %d: server died while being inspected" % rnd)
                break
            finally:
                cli.close()
                srv.kill()
    finally:
        if log_dir is not None and probs:
            dst = os.path.join(log_dir, "trial-%d" % seed)
            shutil.rmtree(dst, ignore_errors=True)
            shutil.copytree(wdir, dst)
        shutil.rmtree(wdir, ignore_errors=True)
    return probs, crashes


def estimate(binpath, shim, seed, ops, size, ntubes):
    """One crash-free run under the shim to learn how many binlog writes/unlinks the workload makes."""
    wdir = tempfile.mkdtemp(prefix="bst-est-")
    sf = os.path.join(wdir, "stats.bin")
    os.mkdir(os.path.join(wdir, "b"))
    srv = Server(binpath, os.path.join(wdir, "b"), size, {"DYLD_INSERT_LIBRARIES": shim, "CRASHINJ_STATS": sf})
    try:
        cli = srv.connect()
        run_ops(cli, Model(), random.Random(seed), ops, ntubes)
        cli.close()
    finally:
        srv.kill()
    with open(sf, "rb") as f:
        raw = f.read()
    shutil.rmtree(wdir, ignore_errors=True)
    v = [int.from_bytes(raw[i:i + 8], "little") for i in range(0, 32, 8)]
    return {"writes": v[0], "bytes": v[1], "unlinks": v[2], "all_bytes": v[3]}


def crash_main(a):
    tmp = tempfile.mkdtemp(prefix="bst-shim-")
    shim = build_shim(tmp)
    est = estimate(a.bin, shim, a.seed, a.ops, a.size, a.tubes)
    total = 0
    failed = 0
    out = []
    for t in range(a.trials):
        seed = a.seed * 1000 + t
        probs, crashes = one_trial(a.bin, shim, seed, a.ops, a.size, a.tubes, a.rounds,
                                   est["writes"], est["unlinks"], a.keep)
        total += 1
        if probs:
            failed += 1
        out.append({"seed": seed, "crashes": crashes, "problems": probs})
        if not a.json:
            print("trial %3d seed %d crashes %s: %s" % (t, seed, ",".join(crashes),
                                                     "ok" if not probs else "%d problem(s)" % len(probs)))
            for p in probs[:6]:
                print("    " + p)
    shutil.rmtree(tmp, ignore_errors=True)
    summary = {"trials": total, "failed": failed, "estimate": est, "results": out}
    if a.json:
        json.dump(summary, sys.stdout)
    else:
        print("%d/%d trials recovered cleanly" % (total - failed, total))
    return 0 if failed == 0 else 1


# ---------------------------------------------------------------- bench

def build_corpus(binpath, wdir, jobs, tubes, seed, size):
    """Pipelined client: put `jobs` jobs, delete about half, bury/delay some."""
    rng = random.Random(seed)
    srv = Server(binpath, wdir, size)
    cli = srv.connect()
    buf, nrep, jid = [], 0, 0
    expect = {"ready": 0, "buried": 0, "delayed": 0}
    state = {}

    def flush():
        nonlocal buf, nrep
        cli.send(b"".join(buf))
        for _ in range(nrep):
            l = cli.line()
            if l.startswith(b"RESERVED"):
                cli.data(int(l.split()[2]))
            elif l.split()[0] not in (b"INSERTED", b"DELETED", b"USING", b"BURIED", b"RELEASED"):
                raise RuntimeError("corpus: %r" % l)
        buf, nrep = [], 0

    cur = None
    for i in range(jobs):
        t = rng.randrange(tubes)
        if t != cur:
            buf.append(b"use bench-%d\r\n" % t)
            nrep += 1
            cur = t
        n = rng.choice((rng.randrange(8, 64), rng.randrange(64, 400)))
        body = rng.getrandbits(8 * n).to_bytes(n, "little")
        buf.append(b"put %d 0 60 %d\r\n%s\r\n" % (rng.randrange(1 << 20), n, body))
        nrep += 1
        jid += 1
        r = rng.random()
        if r < 0.5:
            buf.append(b"delete %d\r\n" % jid)
            nrep += 1
        elif r < 0.6:
            buf.append(b"reserve-job %d\r\nbury %d 1\r\n" % (jid, jid))
            nrep += 2
            state[jid] = "buried"
        elif r < 0.65:
            buf.append(b"reserve-job %d\r\nrelease %d 1 7200\r\n" % (jid, jid))
            nrep += 2
            state[jid] = "delayed"
        else:
            state[jid] = "ready"
        if len(buf) > 600:
            flush()
    flush()
    cli.close()
    srv.kill()
    for s in state.values():
        expect[s] += 1
    return expect


def replay_cpu(binpath, src, size):
    wdir = tempfile.mkdtemp(prefix="bst-rp-")
    shutil.rmtree(wdir)
    shutil.copytree(src, wdir)
    lock = os.path.join(wdir, "lock")
    if os.path.exists(lock):
        os.unlink(lock)
    srv = Server(binpath, wdir, size)
    try:
        cli = srv.connect(timeout=120)
        st = cli.stats()
        cli.close()
    finally:
        srv.kill()
    shutil.rmtree(wdir, ignore_errors=True)
    ru = srv.rusage
    return ru.ru_utime + ru.ru_stime, st


def bench_main(a):
    root = tempfile.mkdtemp(prefix="bst-bench-")
    corpus = os.path.join(root, "c")
    os.mkdir(corpus)
    exp = build_corpus(a.bin, corpus, a.jobs, a.tubes, a.seed, a.size)
    cpus = []
    for _ in range(a.runs):
        c, st = replay_cpu(a.bin, corpus, a.size)
        got = {k: int(st.get("current-jobs-" + k, -1)) for k in exp}
        if got != exp:
            print("replayed job counts %s, expected %s" % (got, exp))
            shutil.rmtree(root, ignore_errors=True)
            return 1
        cpus.append(c)
    cpus.sort()
    files = sorted(os.listdir(corpus))
    shutil.rmtree(root, ignore_errors=True)
    print("binlog files: %d, live jobs: %s" % (len([f for f in files if f.startswith("binlog.")]), exp))
    print("replay cpu (user+sys) seconds: median %.3f  min %.3f  max %.3f" % (cpus[len(cpus) // 2], cpus[0], cpus[-1]))
    return 0


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("crash")
    c.add_argument("--bin", default="./beanstalkd")
    c.add_argument("--trials", type=int, default=20)
    c.add_argument("--seed", type=int, default=1)
    c.add_argument("--ops", type=int, default=600)
    c.add_argument("--rounds", type=int, default=2)
    c.add_argument("--size", type=int, default=8192)
    c.add_argument("--tubes", type=int, default=4)
    c.add_argument("--keep", default=None, help="copy binlog dirs of failing trials here")
    c.add_argument("--json", action="store_true")
    b = sub.add_parser("bench")
    b.add_argument("--bin", default="./beanstalkd")
    b.add_argument("--jobs", type=int, default=40000)
    b.add_argument("--tubes", type=int, default=300)
    b.add_argument("--seed", type=int, default=1)
    b.add_argument("--size", type=int, default=1 << 20)
    b.add_argument("--runs", type=int, default=5)
    a = ap.parse_args()
    a.bin = os.path.abspath(a.bin)
    if a.cmd == "crash":
        if a.keep:
            os.makedirs(a.keep, exist_ok=True)
        return crash_main(a)
    return bench_main(a)


if __name__ == "__main__":
    sys.exit(main())
