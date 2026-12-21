# Competitive analysis

`compare/` measures Prax beside other implementations of what it does: how fast each is on the same work, and where
what each produces differs. It is separate from Prax's own verification and timing, the tests, the suites and the
benchmarks (`./dev.sh test`, `suite`, `bench`), which build only Prax and read only data.

`compare/` is a CMake project of its own. It consumes Prax as an application does, from the installed package, so
Prax's build never fetches or compiles another implementation, and nothing in Prax can come to depend on one.
`./dev.sh compare` builds Prax with its release defaults, installs it under `build-compare`, builds this project
against the installed package, and runs it. `./dev.sh compare list` names the domains.

## Domains

A domain is one area that Prax and other implementations both cover, such as compression. Each has a directory of its
programs, its CMake targets, and a runner (`registry.py`). A domain compares in two ways:

- **Speed.** A program runs the same workloads on each engine, Prax among them, and writes a row for each engine and
  case, `{"engine", "name", "time", "counts", ...}`. The runner prints each case's rows together, each engine's cost as
  a multiple of Prax's. Engines compare on cycles, which suit a machine that runs nothing else, or with
  `./dev.sh compare --instructions` on instructions, which barely move with the machine's load (`speed.py`).
- **Agreement.** A program checks Prax against another implementation case by case: `--list` names the cases, and a
  run of some writes `{"ok", "detail"}` for each. A case that differs is a finding, which the run reports and fails
  on, until it is resolved: in Prax, or in the domain's errata (`<domain>/errata.txt`, in the suites' form), which
  record the cases in which the other implementation is wrong, each with the reason. An entry whose case agrees again
  fails the run too, so the errata hold only what is still true (`errata.py`).

An engine runs in the program's process through its library, or, as a browser or a terminal does, as a process of its
own that the runner drives.

## What flows to Prax's own tiers

Prax's tests, suites and benchmarks may read what a comparison wrote as data, and never its code. The compress domain
writes the streams that the reference encoders make of its inputs to the stream cache, `perf/compress-streams`, which
Prax's compress benchmark decodes; the benchmark leaves out a case whose stream is not cached. The intl domain records
ICU's dates of each calendar and its order of each collation's words under `third_party/intl-references`, which the
intl-calendars and intl-tailorings suites check lib/intl against; a suite whose record is missing is not run. A
generator that records another implementation's answers as a test's expected values runs here too, and its output is
committed with the test.

## CI

A scheduled run of CI builds every domain (`./dev.sh compare --build`), so that the comparisons keep building as Prax
changes, and runs the check of each domain that has one: its programs, briefly, on inputs of the tree's own, such as
the draw domain's page (draw/check), so that cases that read a checkout keep running without it. Pull requests do not
build them.
