#!/usr/bin/env python3
"""What Auto (AUTO-1) does to the photographs of a trial catalogue, through
the trial server's own calls: the real decode (RAW included), the real noise
signal, the real render.

  scripts/trial.sh make auto -n 119 -r 88 -d 0
  scripts/trial.sh serve auto
  scripts/trial_tools/auto_report.py auto /tmp/out [--first recipe-name] [--only RAW|JPEG] [--limit N] [--keep]

For every photograph: a small render before, AutoEnhance, the chain it
saved, a small render after. Writes report.tsv (name, kind, iso, the steps
and their values) and before/ and after/ pictures into the output folder.
--first applies the named recipe before Auto, so Auto is seen on a chain
that already has edits ("before" is then the picture with the recipe).
The edits are removed again unless --keep is given. Only the trial
catalogue is touched.
"""
import csv, json, os, subprocess, sys, sqlite3

here = os.path.dirname(os.path.abspath(__file__))
trial_sh = os.path.join(os.path.dirname(here), 'trial.sh')
RAW = {'.arw', '.cr2', '.dng', '.raf', '.nef', '.orf', '.rw2', '.cr3'}


def call(name, method, body):
    r = subprocess.run([trial_sh, 'call', name, method, json.dumps(body)], capture_output=True, text=True)
    if r.returncode != 0:
        return None, (r.stderr or r.stdout).strip()
    return (json.loads(r.stdout) if r.stdout.strip() else {}), ''


def main():
    args = sys.argv[1:]
    keep = '--keep' in args
    first = args[args.index('--first') + 1] if '--first' in args else None
    only = args[args.index('--only') + 1] if '--only' in args else None
    limit = int(args[args.index('--limit') + 1]) if '--limit' in args else 0
    name, out = args[0], args[1]
    trial = subprocess.run([trial_sh, 'path', name], capture_output=True, text=True).stdout.strip()
    cat = os.path.join(trial, 'home', 'catalogues', 'default')
    db = sqlite3.connect('file:' + os.path.join(cat, 'catalogue.db') + '?mode=ro', uri=True)
    files = [(p, iso) for p, iso in db.execute('select file_path, exif_iso from scanned_files order by file_path')]
    for sub in ('before', 'after'):
        os.makedirs(os.path.join(out, sub), exist_ok=True)
    recipe_id = None
    if first:
        listed, err = call(name, 'RecipesService/ListRecipes', {})
        recipe_id = next((r['id'] for r in listed.get('recipes', []) if r['name'] == first), None)
        if not recipe_id:
            sys.exit(f'no recipe named {first!r}')

    def render(path, folder, stem):
        r, err = call(name, 'AdjustmentsService/ExportRendered',
                      {'file_path': path, 'folder': os.path.join(out, folder), 'format': 'jpeg', 'quality': 92,
                       'max_side': 512, 'name_suffix': 'x', 'overwrite': True})
        if r is None:
            return err
        want = os.path.join(out, folder, stem + '.jpg')
        if r.get('writtenPath') and r['writtenPath'] != want:
            os.replace(r['writtenPath'], want)
        return ''

    with open(os.path.join(out, 'report.tsv'), 'w', newline='') as f:
        w = csv.writer(f, delimiter='\t')
        w.writerow(['name', 'kind', 'iso', 'tools', 'temperature', 'tint', 'in_black', 'in_white', 'gamma', 'contrast',
                    'saturation', 'denoise', 'sharpen', 'error'])
        done = 0
        for path, iso in files:
            ext = os.path.splitext(path)[1].lower()
            kind = 'RAW ' + ext[1:].upper() if ext in RAW else 'JPEG'
            if only and not kind.startswith(only):
                continue
            if limit and done >= limit:
                break
            done += 1
            stem = os.path.basename(path).replace('.', '_')
            error = ''
            if recipe_id:
                r, error = call(name, 'RecipesService/ApplyRecipe', {'file_path': path, 'recipe_id': recipe_id, 'mode': 'replace'})
            error = error or render(path, 'before', stem)
            r, err = call(name, 'RecipesService/AutoEnhance', {'file_path': path})
            if r is None:
                error = error or err
            elif not r.get('success'):
                error = error or r.get('errorMessage', 'refused')
            chain = []
            doc, err = call(name, 'AdjustmentsService/GetAdjustments', {'file_path': path})
            if doc and doc.get('documentJson'):
                chain = [n for n in json.loads(doc['documentJson']).get('chain', [])
                         if str(n.get('group', {}).get('id', '')).startswith('auto-')]
            # The picture after is made whatever Auto said ("nothing to
            # correct" leaves it as it was).
            error = render(path, 'after', stem) or error

            def v(tool, param):
                n = next((n for n in chain if n.get('tool') == tool), None)
                return '' if n is None else n['params'].get(param, '')
            w.writerow([stem + '.jpg', kind, iso or '', ','.join(n['tool'] for n in chain), v('white_balance', 'temperature'),
                        v('white_balance', 'tint'), v('levels', 'in_black'), v('levels', 'in_white'), v('levels', 'gamma'),
                        v('bright_contrast', 'contrast'), v('saturation', 'amount'), v('denoise', 'luminance'),
                        v('sharpen', 'amount'), error.replace('\n', ' ')[:200]])
            f.flush()
            if not keep:
                call(name, 'AdjustmentsService/SetAdjustments',
                     {'file_path': path, 'document_json': json.dumps({'format': 'vurio-adjustments', 'version': 2, 'chain': []}),
                      'step_label': 'Reset'})
    print(os.path.join(out, 'report.tsv'))


if __name__ == '__main__':
    main()
