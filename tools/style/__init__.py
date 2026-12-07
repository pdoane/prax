"""The form of C, C++ and Objective-C source that docs/conventions.md requires: how it is read, and the passes that put
it in that form. Lint checks the form, its fixers apply the passes to hand-written sources, and the generators apply
them to what they write.

The package stands alone: it imports nothing else of tools, so what a generator's run depends on stays narrow
(tools/gen/generate.py)."""
