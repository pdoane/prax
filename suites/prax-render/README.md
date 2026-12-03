# Render checks

`suites/prax-render` holds no files: its cases are the checks of lib/render and of the libraries over it that draw on
the GPU and read back what they drew (tools/suite/render), on every device that the build and the system have, with
validation. Each check judges itself: against a closed form, such as a white furnace or the irradiance of an area
light; against a convergence, such as the path tracer's; or against what another technique, tier or backend draws.
The unit tests check what the same libraries keep and decide on the CPU (tools/harness/render_test.h).

A check is a doctest case of one of three harnesses: `render_checks` (lib/render, its frame renderers and the path
tracer), `model_checks` (lib/model and its USD) and `features_checks` (the render_features example's pages). The
runner (`tools/suite/prax/render.py`) keys a check `<file>:<n>`, by its source file without `check_` and its place in
the file, and runs each harness once over the checks that the run chose.
