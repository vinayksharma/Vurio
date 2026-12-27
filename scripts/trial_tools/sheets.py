#!/usr/bin/env python3
"""Before and after pairs on contact sheets, labelled with what Auto planned.

  sheets.py <before dir> <after dir> <out dir> [pairs per sheet] [report.tsv]

The report is the one auto_report.py or AutoEnhanceCorpus.Report wrote
(default: <after dir>/report.tsv). Needs ImageMagick (`magick`)."""
import csv, os, subprocess, sys
before, after, out = sys.argv[1:4]
per = int(sys.argv[4]) if len(sys.argv) > 4 else 12
os.makedirs(out, exist_ok=True)
report = sys.argv[5] if len(sys.argv) > 5 else os.path.join(after, 'report.tsv')
rows = list(csv.DictReader(open(report), delimiter='\t'))
def label(r):
    p = []
    if r['temperature']: p.append(f"wb {float(r['temperature']):+.2f}/{float(r['tint']):+.2f}")
    if r['in_black']: p.append(f"lv {float(r['in_black']):.2f}-{float(r['in_white']):.2f} g{float(r['gamma']):.2f}")
    if r['contrast']: p.append(f"c {float(r['contrast']):.2f}")
    if r['saturation']: p.append(f"s {float(r['saturation']):+.2f}")
    if r['denoise']: p.append(f"dn {float(r['denoise']):.2f}")
    return r['name'][:22] + '  ' + ' '.join(p)
tmp = os.path.join(out, 'pairs'); os.makedirs(tmp, exist_ok=True)
pairs = []
for i, r in enumerate(rows):
    pair = os.path.join(tmp, f"{i:03d}.jpg")
    subprocess.run(['magick', os.path.join(before, r['name']), '-resize', '300x300', '-background', '#202020', '-gravity', 'center', '-extent', '300x300',
                    '(', os.path.join(after, r['name']), '-resize', '300x300', '-background', '#202020', '-gravity', 'center', '-extent', '300x300', ')',
                    '+append', '-background', 'black', '-fill', 'white', '-font', '/System/Library/Fonts/Supplemental/Arial.ttf', '-pointsize', '15', '-gravity', 'south', '-splice', '0x20', '-annotate', '+0+2', label(r), pair], check=True)
    pairs.append(pair)
for s in range(0, len(pairs), per):
    group = pairs[s:s+per]; rows_ = []
    for k in range(0, len(group), 3):
        row = os.path.join(tmp, f"row{k}.jpg")
        subprocess.run(['magick', *group[k:k+3], '-border', '3', '-bordercolor', 'black', '+append', row], check=True)
        rows_.append(row)
    subprocess.run(['magick', *rows_, '-background', 'black', '-append', '-quality', '88', os.path.join(out, f"sheet{s//per:02d}.jpg")], check=True)
print(len(pairs), 'pairs')
