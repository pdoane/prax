"""Runs an agreement program over its cases: `<program> --list` names them, and `<program> <case>...` writes a line of
JSON for each, {"ok", "detail"}. The cases run in batches across the machine's cores, and are accounted for against the
domain's errata (errata.py)."""

import concurrent.futures
import json
import os
import subprocess

from compare import errata

# The cases that one run of the program checks.
BATCH = 32


def check(program, domain, what):
    """Checks every case of `program` against the errata of `domain`, prints each that fails and the account, and
    returns true if none failed."""
    cases = subprocess.run([program, "--list"], stdout=subprocess.PIPE, check=True).stdout.decode("utf-8").split()
    batches = [cases[at:at + BATCH] for at in range(0, len(cases), BATCH)]

    def run(batch):
        out = subprocess.run([program, *batch], stdout=subprocess.PIPE).stdout.decode("utf-8").splitlines()
        results = [json.loads(line) for line in out]
        # A batch that stopped partway fails the cases that it did not report.
        results += [{"ok": False, "detail": "the program stopped before this case"}] * (len(batch) - len(results))
        return list(zip(batch, results))

    account = errata.Account(domain, what)
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        for results in pool.map(run, batches):
            for case, result in results:
                account.add(case, result["ok"], result["detail"])
    return account.report()


def whole(program, what):
    """Runs a check that compares as one case, `program`, which exits 0 if it agreed. Prints whether it agreed, and
    returns true if it did."""
    agreed = subprocess.run([program]).returncode == 0
    print("%s: %s" % (what, "agrees" if agreed else "differs"))
    return agreed
