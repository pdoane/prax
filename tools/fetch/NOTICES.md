# Notices of fetched media

`./dev.sh fetch` brings into `third_party` the media that the examples show, which is not part of the repository and is
not shipped. Each entry names the work, the fetch that brings it, where it lands, its license, and what the fetch makes
of it. The checkouts and corpora that other fetches bring, such as test suites and fonts, carry their own notices.

## The Table and the Kitten

`./dev.sh fetch videos` → `third_party/videos/cat.mp4`

A ginger cat on a side table, from the Internet Archive (https://archive.org/details/the-table-and-the-kitten), marked
as in the public domain by the Public Domain Mark 1.0 (https://creativecommons.org/publicdomain/mark/1.0/).

## Sintel trailer

`./dev.sh fetch videos` → `third_party/videos/sintel.mp4`, and its encodes `third_party/videos/formats/sintel-*.mp4`

© copyright Blender Foundation | durian.blender.org. The trailer of Sintel
(https://download.blender.org/durian/trailer/), used under the Creative Commons Attribution 3.0 license
(https://creativecommons.org/licenses/by/3.0/). The fetch encodes it again in other formats and bit depths with
ffmpeg; the pictures and sound are otherwise unchanged.

## Cosmos Laundromat

`./dev.sh fetch videos` → `third_party/videos/cosmos`, and its encodes `third_party/videos/formats/cosmos-*.mp4`

© copyright Blender Foundation | cosmoslaundromat.org. A shot of Cosmos Laundromat from its HDR master, which Netflix's
open content keeps among AOM's test materials (https://opencontent.netflix.com/), used under the Creative Commons
Attribution 3.0 license (https://gooseberry.blender.org/license/). The fetch scales its frames to 1920 wide, converts
them to Y'CbCr of 10 bits, and encodes them in each format.

## The incremental example's pictures

`./dev.sh fetch incremental` → `third_party/incremental`

- `baseline.jpg`: the photograph of clouds of the magic8 sample of prince-samples
  (https://github.com/yeslogic/prince-samples), © YesLogic, used under the Creative Commons Attribution 4.0 International
  license.
- `progressive.jpg` and `wave.gif`: screenshots of the models DragonDispersion and MorphStressTest of the Khronos glTF
  Sample Assets (https://github.com/KhronosGroup/glTF-Sample-Assets), used under the Creative Commons Attribution 4.0
  International license, as each model's LICENSE.md gives it.

The example encodes PNGs from `baseline.jpg` as it runs.
