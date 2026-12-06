"""The errata of a domain: the cases in which Prax and another implementation differ and Prax is right, each with the
reason, in `compare/<domain>/errata.txt`, in the form of the suites' errata (tools/suite/corpus.py, read_errata).

A check accounts for each case that it compares. A case that differs and has an entry passes. A case that differs
without one fails, as does an entry whose case now agrees, so that the errata hold only what is still true.
"""

import os

from compare import build
from tools.suite import corpus


def path(domain):
    """Returns the path of the errata of `domain`."""
    return os.path.join(build.SOURCE, domain, "errata.txt")


class Account:
    """The outcome of one check of a domain's cases against its errata."""

    def __init__(self, domain, what):
        self.what = what
        self.errata = corpus.read_errata(path(domain))
        self.cases = 0
        self.recorded = 0
        self.unrecorded = []    # (key, detail) of each case that differs without an entry
        self.stale = []         # the keys of entries whose cases agree

    def add(self, key, agrees, detail=""):
        """Accounts for the case `key`, which agrees or differs as `detail` says."""
        self.cases += 1
        if key in self.errata:
            if agrees:
                self.stale.append(key)
            else:
                self.recorded += 1
        elif not agrees:
            self.unrecorded.append((key, detail))

    def report(self):
        """Prints each case that fails and the account's line, and returns true if no case failed."""
        for key, detail in self.unrecorded:
            print("%s: %s: %s" % (self.what, key, detail))
        for key in self.stale:
            print("%s: %s: agrees, and its entry in the errata is to be removed" % (self.what, key))
        print("%s: %d cases: %d agree, %d differ as the errata record, %d differ without an entry, %d stale entries"
              % (self.what, self.cases, self.cases - self.recorded - len(self.unrecorded), self.recorded,
                 len(self.unrecorded), len(self.stale)))
        return not self.unrecorded and not self.stale
