# Draco streams

`suites/prax-draco` holds no files: its cases are streams that Draco's reference encoder writes as the suite runs, of
generated meshes and point clouds. The runner (`tools/suite/prax/draco.py`) and its harness
(`tools/suite/draco/draco_encoded.cpp`) decode each stream with lib/draco and with the reference decoder, which must
give the same faces, the same points in the same order, and the same value of every attribute to the bit.

| part | streams |
| --- | --- |
| `speeds` | each shape at every speed, by each Edgebreaker traversal and by the sequential method |
| `attributes` | each shape with each set of attributes |
| `schemes` | each shape with each prediction scheme forced on each kind of attribute, and on all of them |
| `quantization` | each shape at each quantization, and with none |
| `large` | a mesh of enough faces for the larger alphabets of the valence traversal, and wide indices |
| `metadata` | a stream with metadata of the geometry and of an attribute |
| `points` | point clouds coded in order |
| `damaged` | streams of a shape cut short at every length and with each byte changed, which lib/draco must refuse or decode without reading outside them |

The sanitizer build sees what a damaged case cannot, a read or a write out of bounds: `./dev.sh suite asan prax-draco`.
