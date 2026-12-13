"""The storage domain: lib/storage's database beside SQLite's, on reads, scans and commits of each durability, alone and
beside a writer in another process (storage/storage_compare.cpp).

The engines compare on time, whatever the measure asked for: a commit waits on the disk, which retires no instructions
and spends no cycles, and that wait is most of what a durable commit costs. The databases are made under the
comparisons' build, on the disk that holds it.
"""

import argparse
import os

from compare import build, speed


def run(argv, measure):
    parser = argparse.ArgumentParser(prog="./dev.sh compare storage")
    parser.add_argument("cases", nargs="*", help="cases by the start of the name, as read or write 1; every case by "
                        "default")
    args = parser.parse_args(argv)
    directory = os.path.join(build.ROOT, "storage-databases")
    return speed.table([build.program("storage_compare"), "--directory", directory, *args.cases], "storage_compare",
                       "time")
