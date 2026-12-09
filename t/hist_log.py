#!/usr/bin/env python3
#
# hist_log.py
#
# Test the completion latency histogram log (write_hist_log +
# log_hist_msec). Every row of the histogram log, summed per direction and
# bucket, must equal the clat_ns bins reported in the json+ output of the
# same run, both with and without group_reporting. This also covers jobs
# that never fill a single log_hist_msec window and log_hist_coarseness.
#
# Previous bugs caused:
#  - the trailing partial window (and every row of short jobs) to be missing
#  - statistics resets (ramp time, latency_target) to produce underflowed,
#    close to 2^64 bucket counts
#  - one dense 1856-bucket snapshot per window to be retained in memory
#
# USAGE
# python hist_log.py [-f fio-executable]
#
# EXAMPLES
# python t/hist_log.py
# python t/hist_log.py -f ./fio
#
# REQUIREMENTS
# Python 3.5+

import argparse
import glob
import json
import os
import subprocess
import sys

PLAT_NR = 29 * 64
DDIR_READ = 0
DDIR_WRITE = 1


def parse_args():
    parser = argparse.ArgumentParser()
    parser.add_argument('-f', '--fio',
                        help='path to fio executable (e.g., ./fio)')
    return parser.parse_args()


def run_fio(fio, tag, fio_args):
    args = [fio, '--name=' + tag, '--ioengine=null', '--thread',
            '--bs=4k', '--iodepth=8', '--output-format=json+',
            '--output=' + tag + '.json',
            '--write_hist_log=' + tag] + fio_args
    subprocess.check_output(args, stderr=subprocess.STDOUT)


def hist_totals(tag, coarseness):
    """Return (per_file, rows, max_bucket) for one fio run's hist logs."""
    stride = 1 << coarseness
    want_columns = 3 + PLAT_NR // stride
    per_file = {}
    rows = 0
    max_bucket = 0

    for filename in sorted(glob.glob(tag + '_clat_hist.*.log')):
        totals = {DDIR_READ: 0, DDIR_WRITE: 0}
        with open(filename) as f:
            for line in f:
                values = [int(x) for x in line.split(',')]
                assert len(values) == want_columns, \
                    '{}: {} columns, expected {}'.format(
                        filename, len(values), want_columns)
                ddir = values[1]
                bucket_sum = sum(values[3:])
                totals[ddir] += bucket_sum
                max_bucket = max(max_bucket, max(values[3:]))
                rows += 1
        per_file[filename] = totals
    return per_file, rows, max_bucket


def json_bins(job, direction):
    return sum(job[direction]['clat_ns'].get('bins', {}).values())


def check_equal(label, got, expected):
    ok = got == expected
    print(('PASS' if ok else 'FAIL'), label,
          'hist={} json={}'.format(got, expected))
    return ok


def main():
    args = parse_args()
    if args.fio:
        fio = args.fio
    else:
        fio = os.path.join(os.path.dirname(__file__), '../fio')
        if not os.path.exists(fio):
            fio = 'fio'
    print('fio path is', fio)

    failures = 0

    # time_based randrw, exercising jobs/group_reporting/window/coarseness
    cases = []
    for numjobs in (1, 2, 4):
        for group_reporting in (False, True):
            for log_hist_msec in (2, 500, 1000):
                for coarseness in (0, 1, 2):
                    cases.append((numjobs, group_reporting,
                                  log_hist_msec, coarseness))

    for index, (numjobs, group_reporting, msec, coarseness) in enumerate(cases):
        tag = 'histtb{}'.format(index)
        fio_args = ['--rw=randrw', '--size=1g', '--time_based',
                    '--runtime=2', '--numjobs={}'.format(numjobs),
                    '--log_hist_msec={}'.format(msec),
                    '--log_hist_coarseness={}'.format(coarseness)]
        if group_reporting:
            fio_args.append('--group_reporting')

        run_fio(fio, tag, fio_args)
        with open(tag + '.json') as f:
            data = json.load(f)
        per_file, rows, max_bucket = hist_totals(tag, coarseness)

        json_read = sum(json_bins(job, 'read') for job in data['jobs'])
        json_write = sum(json_bins(job, 'write') for job in data['jobs'])
        hist_read = sum(t[DDIR_READ] for t in per_file.values())
        hist_write = sum(t[DDIR_WRITE] for t in per_file.values())

        label = 'tb jobs={} group={} msec={} coarse={}'.format(
            numjobs, group_reporting, msec, coarseness)
        if not check_equal(label + ' read', hist_read, json_read):
            failures += 1
        if not check_equal(label + ' write', hist_write, json_write):
            failures += 1

        # A 2s run produces roughly runtime*1000/msec windows per direction;
        # allow slack for the trailing partial window and scheduling.
        expected_per_job = max(1, 2000 // msec)
        if not (numjobs * expected_per_job <=
                rows <= numjobs * (expected_per_job + 2) * 2):
            print('FAIL', label, 'rows={} out of range'.format(rows))
            failures += 1

        # No underflow/overflow style bucket counts are possible.
        if max_bucket >= 2 ** 63:
            print('FAIL', label, 'implausible bucket count', max_bucket)
            failures += 1

        # Without group_reporting every job log must match its own json job
        if not group_reporting:
            for job_index, job in enumerate(data['jobs'], start=1):
                matches = glob.glob('{}_clat_hist.{}.log'.format(
                    tag, job_index))
                if not matches:
                    print('FAIL', label, 'missing job log', job_index)
                    failures += 1
                    continue
                totals = per_file[matches[0]]
                if not check_equal(label + ' job{} read'.format(job_index),
                                   totals[DDIR_READ],
                                   json_bins(job, 'read')):
                    failures += 1
                if not check_equal(label + ' job{} write'.format(job_index),
                                   totals[DDIR_WRITE],
                                   json_bins(job, 'write')):
                    failures += 1

    # randread only
    tag = 'histrr'
    run_fio(fio, tag, ['--rw=randread', '--size=1g', '--time_based',
                       '--runtime=2', '--numjobs=3', '--group_reporting',
                       '--log_hist_msec=500'])
    with open(tag + '.json') as f:
        data = json.load(f)
    per_file, _rows, max_bucket = hist_totals(tag, 0)
    json_read = sum(json_bins(job, 'read') for job in data['jobs'])
    if not check_equal('randread read',
                       sum(t[DDIR_READ] for t in per_file.values()),
                       json_read):
        failures += 1
    if sum(t[DDIR_WRITE] for t in per_file.values()) != 0:
        print('FAIL randread produced write samples')
        failures += 1

    # Short job which never completes a full log_hist_msec window: the
    # trailing partial window must still be logged.
    tag = 'histsj'
    run_fio(fio, tag, ['--rw=randrw', '--size=16m', '--numjobs=1',
                       '--group_reporting', '--log_hist_msec=500'])
    with open(tag + '.json') as f:
        data = json.load(f)
    per_file, rows, _max_bucket = hist_totals(tag, 0)
    if rows == 0:
        print('FAIL short job produced no hist rows')
        failures += 1
    job = data['jobs'][0]
    if not check_equal('short job read',
                       sum(t[DDIR_READ] for t in per_file.values()),
                       json_bins(job, 'read')):
        failures += 1
    if not check_equal('short job write',
                       sum(t[DDIR_WRITE] for t in per_file.values()),
                       json_bins(job, 'write')):
        failures += 1

    print('{} failure(s)'.format(failures))
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
