#!/usr/bin/env python3
"""Writes a `perf script` dump shaped like the ones we pull from the C++ service hosts.

usage: gen_service_profile.py <seed> <nsamples> > profile.txt
"""
import random, sys

TMPL = ["std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> >",
        "std::vector<unsigned long, std::allocator<unsigned long> >",
        "absl::lts_20230802::flat_hash_map<std::basic_string_view<char>, Entry*>",
        "Eigen::Matrix<float, -1, -1, 0, -1, -1>", "folly::Range<char const*>",
        "boost::asio::detail::executor_function", "grpc_core::RefCountedPtr<grpc_core::Subchannel>",
        "std::function<void (std::shared_ptr<rpc::Call>)>"]

def make_funcs(rnd, n, mode):
    funcs = []
    for i in range(n):
        k = rnd.random()
        if mode == "java" and k < 0.5:
            parts = ["Lcom/acme/svc/%s%d;::%s" % (rnd.choice(["Router", "Codec", "Cache", "Pool"]), rnd.randrange(400),
                                                  rnd.choice(["handle", "encode", "get", "run", "apply"]))
                     for _ in range(rnd.randint(1, 4))]
            name, mod = "->".join(parts), "/tmp/perf-%d.map" % 31337
        elif k < (0.35 if mode == "churn" else 0.5):
            ns = rnd.choice(["svc", "svc::io", "svc::index", "rpc::server", "storage::lsm", "(anonymous namespace)"])
            nargs = rnd.randint(0, 2) if mode == "churn" else rnd.randint(1, 4)
            targs = ", ".join(rnd.choice(TMPL) for _ in range(nargs))
            cls = "Handler%d<%s>" % (i, targs) if nargs else "Handler%d" % i
            name = "%s::%s::process_%d(%s, int) const" % (ns, cls, i, rnd.choice(TMPL))
            mod = rnd.choice(["/opt/svc/bin/svc-server", "/opt/svc/lib/libsvc_core.so", "/usr/lib/x86_64-linux-gnu/libstdc++.so.6.0.30"])
        elif k < 0.62:
            name = "_ZN7svc_gw%d7handler%dHandler$LT$T$C$S$GT$4poll%d17h%016xE" % (i % 9, i % 13, i, rnd.getrandbits(64))
            name = "svc_gw::handler::Handler$LT$T$C$S$GT$::poll_%d::h%016x" % (i, rnd.getrandbits(64))
            mod = "/opt/svc/bin/svc-gateway"
        elif k < 0.8:
            name = rnd.choice(["tcp_sendmsg", "ep_poll", "do_syscall_64", "entry_SYSCALL_64_after_hwframe", "__x64_sys_futex",
                               "futex_wait", "schedule", "__schedule", "copy_user_enhanced_fast_string", "asm_exc_page_fault"]) + "_%d" % i
            mod = rnd.choice(["[kernel.kallsyms]", "/usr/lib/debug/boot/vmlinux-6.1.0-17-amd64", "[nf_conntrack]"])
        elif k < 0.88:
            name = "[unknown]"
            mod = rnd.choice(["[unknown]", "/usr/lib/x86_64-linux-gnu/libc.so.6", "/opt/svc/lib/libjemalloc.so.2"])
        else:
            name = "%s_%d" % (rnd.choice(["__memmove_avx_unaligned_erms", "__libc_malloc", "pthread_mutex_lock", "__GI___libc_write", "inflate_fast"]), i)
            mod = "/usr/lib/x86_64-linux-gnu/libc.so.6"
        base = rnd.getrandbits(40) | (0x7f0000000000 if not mod.startswith("[") else 0xffffffff80000000)
        funcs.append((name, mod, base))
    return funcs

def line(name, mod, base, off):
    if name == "[unknown]":
        return "\t%16x %s (%s)\n" % (base + off, name, mod)
    return "\t%16x %s+0x%x (%s)\n" % (base + off, name, off, mod)

def main(seed, nsamples, mode, w):
    rnd = random.Random(seed)
    nf = {"cpp": 1500, "churn": 6000, "java": 2000}[mode]
    funcs = make_funcs(rnd, nf, mode)
    # call sites: each caller frame has 1-4 fixed return addresses
    sites = [[line(f[0], f[1], f[2], rnd.randrange(16, 4096)) for _ in range(rnd.randint(1, 4))] for f in funcs]
    ntpl = {"cpp": 900, "churn": 5000, "java": 1200}[mode]
    dlo, dhi = {"cpp": (14, 64), "churn": (3, 12), "java": (10, 40)}[mode]
    roots = [rnd.randrange(nf) for _ in range(8)]
    templates = []
    for t in range(ntpl):
        st = [roots[t % 8]] + [rnd.randrange(nf) for _ in range(rnd.randint(dlo, dhi))]
        templates.append(st)
    comms = ["svc-server", "V8 WorkerThread", "tokio-runtime-w", "grpc_global_tim", "kworker/3:1H"]
    if mode == "java":
        comms = ["java", "java", "C2 CompilerThre", "VM Thread"]
    leaf_span = 64 if mode == "cpp" else 1 << 20
    t0 = 12000.0
    out = []
    for s in range(nsamples):
        r = rnd.random()
        ti = min(int(rnd.paretovariate(1.05)) - 1, ntpl - 1) if r < 0.7 else rnd.randrange(ntpl)
        tpl = templates[ti]
        cut = rnd.randint(max(2, len(tpl) - 6), len(tpl))
        comm = comms[rnd.randrange(len(comms))]
        pid = (4012, 4013, 977)[rnd.randrange(3)]
        t0 += rnd.random() * 0.001
        out.append("%s %d/%d [%03d] %.6f: %10d cycles:u: \n" % (comm, pid, pid + rnd.randrange(30), rnd.randrange(32), t0, rnd.randint(1000, 400000)))
        leaf = funcs[tpl[cut - 1]]
        out.append(line(leaf[0], leaf[1], leaf[2], rnd.randrange(leaf_span)))
        for fi in reversed(tpl[:cut - 1]):
            ss = sites[fi]
            out.append(ss[rnd.randrange(len(ss))])
        out.append("\n")
        if len(out) > 200000:
            w.write("".join(out)); out.clear()
    w.write("".join(out))

if __name__ == "__main__":
    main(int(sys.argv[1]), int(sys.argv[2]), "cpp", sys.stdout)
