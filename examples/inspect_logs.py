#! /usr/bin/env python3
"""
Load ULog files with pyulog and print what came out of them.

Without arguments it goes over the logs in examples/damaged_logs/ plus the
undamaged test/sample_log_small.ulg for comparison.
"""
import contextlib
import glob
import io
import os
import resource
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from pyulog import ULog  # pylint: disable=wrong-import-position


def inspect(path):
    start_cpu = time.process_time()
    try:
        with contextlib.redirect_stdout(io.StringIO()) as warnings:
            ulog = ULog(path)
    except Exception as ex:  # pylint: disable=broad-except
        print('%-28s %s: %s' % (os.path.basename(path), type(ex).__name__, str(ex)[:80]))
        return
    cpu = time.process_time() - start_cpu
    rows = sum(len(d.data['timestamp']) for d in ulog.data_list if 'timestamp' in d.data)
    rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform == 'darwin':
        rss //= 1024
    print('%-28s topics=%-3d rows=%-7d log_msgs=%-4d params_changed=%-4d corrupt=%-5s '
          'cpu=%.2fs maxrss=%dMiB warnings=%d' % (
              os.path.basename(path), len(ulog.data_list), rows, len(ulog.logged_messages),
              len(ulog.changed_parameters), ulog.file_corruption, cpu, rss // 1024,
              len(warnings.getvalue().splitlines())))


def main():
    paths = sys.argv[1:] or (
        [os.path.join(ROOT, 'test', 'sample_log_small.ulg')] +
        sorted(glob.glob(os.path.join(ROOT, 'examples', 'damaged_logs', '*.ulg'))))
    if len(paths) == 1:
        inspect(paths[0])
        return
    for path in paths:  # one process per file so that maxrss belongs to that file
        subprocess.run([sys.executable, os.path.abspath(__file__), path], check=False)


if __name__ == '__main__':
    main()
