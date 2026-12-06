# exr scoreboard

The cases that a plain run passes, by part of the suite, and the rate. The run writes this table, and
the diff of a change to it is what the change did.

| Part           |   Cases | Passing |
|----------------|--------:|--------:|
| openexr-images | 283/283 |  100.0% |
| **total**      | 283/283 |  100.0% |

Of the 283 files, 198 are refused, as OpenEXR refuses them or as deep data alone, which lib/exr does not read.
