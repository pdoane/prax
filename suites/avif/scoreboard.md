# avif scoreboard

The cases that a plain run passes, by part of the suite, and the rate. The run writes this table, and
the diff of a change to it is what the change did.

| Part      |   Cases | Passing |
|-----------|--------:|--------:|
| av1-avif  | 104/104 |  100.0% |
| libavif   |   64/64 |  100.0% |
| **total** | 168/168 |  100.0% |

Of the 168 files, 159 decode with both, and 2 are refused by both. 828608464 samples are compared, and the
largest difference of a sample of an image that matches is 1 step.
