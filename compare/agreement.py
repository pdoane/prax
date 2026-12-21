"""Runs an agreement program over its cases: `<program> --list` names them, and `<program> <case>...` writes a line of
JSON for each, {"ok", "detail"}. The cases run in batches across the machine's cores, and are accounted for against the
domain's errata (errata.py). A case at which the program stops fails, and the rest of its batch runs again."""

import concurrent.futures
import json
import os
import subprocess

from compare import errata

# The cases that one run of the program checks.
BATCH = 32


def check(program, domain, what, options=(), match=()):
    """Checks the cases of `program` against the errata of `domain`, prints each that fails and the account, and
    returns true if none failed. `options` precede the arguments of each run of the program. The cases are those whose
    names hold one of the words of `match`, or every case."""
    command = [program, *options]
    cases = subprocess.run(command + ["--list"], stdout=subprocess.PIPE, check=True).stdout.decode("utf-8").splitlines()
    cases = [case for case in cases if case and (not match or any(word in case for word in match))]
    batches = [cases[at:at + BATCH] for at in range(0, len(cases), BATCH)]

    def run(batch):
        # A run that stops partway fails the case that it stopped at, and the cases after it run again.
        results = []
        while len(results) < len(batch):
            rest = batch[len(results):]
            done = subprocess.run(command + rest, stdout=subprocess.PIPE)
            results += [json.loads(line) for line in done.stdout.decode("utf-8").splitlines()][:len(rest)]
            if len(results) < len(batch):
                results.append({"ok": False, "detail": "the program stopped at this case (%d)" % done.returncode})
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
