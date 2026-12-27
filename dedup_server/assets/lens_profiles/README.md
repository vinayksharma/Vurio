# Lens profiles

`lensfun.json` holds the lens calibrations of the Lensfun project
(https://lensfun.github.io), release 0.3.4, `data/db`: 948 cameras and
1,294 lenses with at least one calibration.

**Licence.** The Lensfun database is licensed under the Creative Commons
Attribution-ShareAlike 3.0 Unported licence (CC BY-SA 3.0,
https://creativecommons.org/licenses/by-sa/3.0/). This file is an
adaptation of it (a change of format and a selection, see below) and is
under the same licence. Credit: the Lensfun contributors.

Nothing of the Lensfun library (LGPL 3) is used or linked. The server
reads this data with its own code (`src/adjustments/lens_profiles.cpp`).

**What was changed.** `scripts/lensfun_to_json.py` turns the XML files
into one JSON file and keeps only what the `lens` tool uses: camera and
lens names, mounts and which mounts take which lenses, crop factors,
aspect ratios, and the distortion, lateral colour and vignetting
calibrations. Left out: 5 `poly5` distortion entries (no PTLens form),
the `c` terms of 208 `poly3` colour entries, field of view, real focal
length and crop calibrations. Numbers are written with 7 significant
digits.

**To update** from a newer Lensfun release whose database is still
format version 1:

    python3 -I scripts/lensfun_to_json.py <lensfun>/data/db assets/lens_profiles/lensfun.json <version>

and update the numbers above from what the script prints. The file is
embedded in the server at build time.
