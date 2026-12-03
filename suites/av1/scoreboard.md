# av1 scoreboard

The cases that a plain run passes, by part of the suite, and the rate. The run writes this table, and
the diff of a change to it is what the change did.

| Part             |   Cases | Passing |
|------------------|--------:|--------:|
| av1-avif         | 151/151 |  100.0% |
| libavif          | 195/195 |  100.0% |
| aom-test-vectors | 273/273 |  100.0% |
| **total**        | 619/619 |  100.0% |

Of the 619 cases, 619 decode to dav1d's pictures, 0 differ from them, 0 that dav1d decodes are refused
by lib/av1 as NotSupported, and 0 are refused by both decoders. 413502674 samples are compared. lib/heif
refuses 0 AVIF files, which have no cases.
