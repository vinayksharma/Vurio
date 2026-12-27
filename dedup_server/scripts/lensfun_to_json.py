#!/usr/bin/env python3
"""Turn a Lensfun database (data/db/*.xml, format version 1) into the one
JSON file the server reads: assets/lens_profiles/lensfun.json.

    python3 -I scripts/lensfun_to_json.py <lensfun>/data/db assets/lens_profiles/lensfun.json <version>

The data is Lensfun's (https://lensfun.github.io), CC BY-SA 3.0; see
assets/lens_profiles/README.md. Only what the `lens` tool uses is kept:

  mounts   mount -> the other mounts whose lenses fit it
  cameras  [maker, model, mount, crop factor, other names...]
  lenses   maker, model, other names, mounts, crop factor, aspect ratio,
           type, and three tables:
    d  [focal, a, b, c]            distortion, PTLens form (poly3 k1 is b)
    t  [focal, vr, vb, br, bb]     lateral colour, poly3 without its c terms
                                   (linear kr, kb is vr, vb)
    v  [focal, aperture, distance, k1, k2, k3]   vignetting, "pa"

Left out, and counted on stderr: poly5 distortion (no PTLens form) and the
c terms of a poly3 colour entry.
"""
import glob
import json
import os
import sys
import xml.etree.ElementTree as ET


def names(node, tag):
    plain = [e.text.strip() for e in node.findall(tag) if e.get("lang") is None and e.text]
    other = [e.text.strip() for e in node.findall(tag) if e.get("lang") == "en" and e.text]
    return plain + [n for n in other if n not in plain]


def f(node, key, default=0.0):
    v = node.get(key)
    return float(v) if v is not None else default


def r(x):
    return float("%.7g" % x)


def main():
    src, out, version = sys.argv[1], sys.argv[2], sys.argv[3]
    cameras, lenses, mounts = [], [], {}
    skipped_poly5 = dropped_c = 0
    for path in sorted(glob.glob(os.path.join(src, "*.xml"))):
        root = ET.parse(path).getroot()
        for mount in root.findall("mount"):
            name = mount.findtext("name")
            compat = [c.text.strip() for c in mount.findall("compat") if c.text]
            if name and compat:
                mounts[name.strip()] = compat
        for cam in root.findall("camera"):
            maker, model = names(cam, "maker"), names(cam, "model")
            mount = cam.findtext("mount")
            if not maker or not model or not mount:
                continue
            cameras.append([maker[0], model[0], mount.strip(), r(float(cam.findtext("cropfactor") or 1.0))] + model[1:])
        for lens in root.findall("lens"):
            maker, model = names(lens, "maker"), names(lens, "model")
            if not model:
                continue
            cal = lens.find("calibration")
            d, t, v = [], [], []
            if cal is not None:
                for e in cal.findall("distortion"):
                    m = e.get("model")
                    if m == "ptlens":
                        d.append([f(e, "focal"), f(e, "a"), f(e, "b"), f(e, "c")])
                    elif m == "poly3":
                        d.append([f(e, "focal"), 0.0, f(e, "k1"), 0.0])
                    elif m == "poly5":
                        skipped_poly5 += 1
                for e in cal.findall("tca"):
                    m = e.get("model")
                    if m == "linear":
                        t.append([f(e, "focal"), f(e, "kr", 1.0), f(e, "kb", 1.0), 0.0, 0.0])
                    elif m == "poly3":
                        if f(e, "cr") or f(e, "cb"):
                            dropped_c += 1
                        t.append([f(e, "focal"), f(e, "vr", 1.0), f(e, "vb", 1.0), f(e, "br"), f(e, "bb")])
                for e in cal.findall("vignetting"):
                    if e.get("model") == "pa":
                        v.append([f(e, "focal"), f(e, "aperture"), f(e, "distance"), f(e, "k1"), f(e, "k2"), f(e, "k3")])
            if not (d or t or v):
                continue
            entry = {
                "maker": maker[0] if maker else "",
                "model": model[0],
                "mounts": [m.text.strip() for m in lens.findall("mount") if m.text],
                "crop": r(float(lens.findtext("cropfactor") or 1.0)),
                "aspect": 1.5,
                "type": (lens.findtext("type") or "rectilinear").strip(),
            }
            if model[1:]:
                entry["names"] = model[1:]
            ar = lens.findtext("aspect-ratio")
            if ar:
                a, _, b = ar.partition(":")
                entry["aspect"] = r(float(a) / float(b)) if b else r(float(a))
            for key, rows in (("d", d), ("t", t), ("v", v)):
                if rows:
                    entry[key] = [[r(x) for x in row] for row in sorted(rows)]
            lenses.append(entry)
    doc = {
        "source": "Lensfun " + version + " (https://lensfun.github.io), data/db",
        "licence": "CC BY-SA 3.0",
        "mounts": mounts,
        "cameras": cameras,
        "lenses": lenses,
    }
    with open(out, "w") as fh:
        json.dump(doc, fh, separators=(",", ":"), ensure_ascii=False)
        fh.write("\n")
    sys.stderr.write("%d cameras, %d lenses; %d poly5 distortion entries left out, %d colour entries lost their c terms\n"
                     % (len(cameras), len(lenses), skipped_poly5, dropped_c))


if __name__ == "__main__":
    main()
