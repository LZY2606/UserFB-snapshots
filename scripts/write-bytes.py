#!/usr/bin/env python3
"""Run TestPruneWindow in its own process and print how many bytes that
process wrote in total (macOS: proc_pid_rusage logical_writes; Linux:
/proc/<pid>/io wchar), next to the bytes the workload appended."""
import ctypes, os, subprocess, sys, tempfile, threading

FIELDS = ("user_time system_time pkg_idle_wkups interrupt_wkups pageins wired_size resident_size phys_footprint "
          "proc_start_abstime proc_exit_abstime child_user_time child_system_time child_pkg_idle_wkups "
          "child_interrupt_wkups child_pageins child_elapsed_abstime diskio_bytesread diskio_byteswritten "
          "cpu_time_qos_default cpu_time_qos_maintenance cpu_time_qos_background cpu_time_qos_utility "
          "cpu_time_qos_legacy cpu_time_qos_user_initiated cpu_time_qos_user_interactive billed_system_time "
          "serviced_system_time logical_writes").split()


def written(pid):
    if sys.platform == "darwin":
        class RU(ctypes.Structure):
            _fields_ = [("uuid", ctypes.c_uint8 * 16)] + [(n, ctypes.c_uint64) for n in FIELDS] + \
                       [("pad", ctypes.c_uint64 * 16)]
        ru = RU()
        if ctypes.CDLL("/usr/lib/libproc.dylib").proc_pid_rusage(pid, 4, ctypes.byref(ru)) != 0:
            return None
        return ru.logical_writes
    try:
        with open(f"/proc/{pid}/io") as f:
            for line in f:
                if line.startswith("wchar:"):
                    return int(line.split()[1])
    except OSError:
        return None


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    tmp = tempfile.mkdtemp()
    binary = os.path.join(tmp, "rawdb.test")
    subprocess.run(["go", "test", "-c", "-o", binary, "./core/rawdb"], cwd=root, check=True)
    p = subprocess.Popen([binary, "-test.run", "^TestPruneWindow$", "-test.count=1", "-test.v"],
                         stdout=subprocess.PIPE, text=True, cwd=tmp)
    last = [0]
    stop = threading.Event()

    def poll():
        while not stop.is_set():
            v = written(p.pid)
            if v:
                last[0] = v
            stop.wait(0.01)
    th = threading.Thread(target=poll)
    th.start()
    out = p.stdout.read()
    p.wait()
    stop.set()
    th.join()
    sys.stdout.write(out)
    print(f"process wrote about {last[0]} bytes")


if __name__ == "__main__":
    main()
