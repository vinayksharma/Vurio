# CAT-1..5 — Catalogues: a library is one folder; drag and drop adds to it

Designed 2026-12-19 with the owner; CAT-1..5 implemented the same day. A
**catalogue** is one folder holding a library's database, its caches and the
photos imported into it. The app can know several; a server runs on exactly
one. Dropping photos on the app adds them to the open catalogue, by copy
(import) or by reference (link).

## 1. Owner decisions

| # | Decision |
|---|---|
| 1 | One database per catalogue. The library database moves into the catalogue folder unchanged; no table gains a catalogue column. |
| 2 | A catalogue is created from a unique name, and the name is its folder name. Default place `~/Pictures/Vurio/<Name>`; the user may choose another parent, and choosing another place later **moves** the folder. |
| 3 | A catalogue whose folder is missing is broken; offer to locate it (the user may have moved it). |
| 4 | Recipes and app-wide settings belong to the app, not to a catalogue: an app database. |
| 5 | The first catalogue is called `default`. Nothing has shipped, so there is no upgrade code: a launch with no catalogues creates an empty `default`. (The owner's dev library was moved in by hand on 2026-12-19.) |
| 6 | Drop on the app: one Import-or-Link choice for the whole batch, files and folders alike. |
| 7 | Import **copies** into `<catalogue>/vurio/<yyyy-mm-dd>/`, the day taken from the EXIF capture date, else the file's creation date. The destination is not pickable. A dropped folder is restructured into the day folders; the originals are never touched. |
| 8 | Link adds each dropped file's path as a one-off; a dropped folder becomes a scanned location. |
| 9 | Deleting a catalogue never deletes photos: database, caches and everything else go, the `vurio/` day folders and the files in them stay. Afterwards the user is told where they are (reveal in Finder). |
| 10 | Launch reopens the last catalogue used; switching, creating and locating live in a Catalogue menu. |
| 11 | Files the app cannot read (documents, video) are skipped and listed after the drop. |

Renaming a catalogue renames its folder (asked 2026-12-19, not answered; it
follows from 2).

## 2. On disk

```
~/.vurio/                      the app's own folder (VURIO_APP_HOME overrides it)
  app.db                       catalogues (the list), recipes, user_settings (theme, …)
  scratch/<pid>/               stand-in for a server whose catalogue did not open
  instances/<pid>/             BROKER-1, unchanged

<Name>/                        a catalogue
  catalogue.json               {format: "vurio-catalogue", version, id, name, created_at}
  catalogue.db                 the library database (what data/dedup_server.db was)
  .lock                        flock held by the server that has it open
  cache/thumbnails|previews|fullres   kept out of Time Machine
  pending_edits/               ADJ-1 spool
  vurio/<yyyy-mm-dd>/          imported photos (CAT-4); a built-in scanned location
  linked/                      one symbolic link per linked photo (CAT-4); a built-in
                               scanned location from the first link on, edit files beside the links
```

`catalogue.json`'s `id` is the catalogue's identity: the list in `app.db`
stores id, name and path, and a folder is accepted for a list entry only when
the ids match. That is what makes "locate" safe.

`database.path` and `cache.*.location` are no longer settings: the server
takes every storage path from the open catalogue (`Catalogue::Paths`). The
keys remain in `config.schema.json` only because unit tests build caches from
a configuration.

## 3. CAT-1 — storage foundation (done)

`catalogue/catalogue.{hpp,cpp}` (folder, manifest, lock, name rules),
`database/catalogues_ops` (the list), `catalogue/catalogue_manager` (which
one a server opens). Tests: `tests/unit/test_catalogue.cpp`.

- **Choice at start.** `--catalogue <name|id|folder>` or `VURIO_CATALOGUE`,
  else `catalogue.next` (left by a session that switched catalogues; read
  once), else `catalogue.default` (the user's choice in Settings; the first
  catalogue opened until they make one), else the most recently opened, else
  create `default`. Opening another catalogue is for that session only: the
  next launch opens the default again. A folder the app has not met but which holds
  a catalogue is added to the list (a catalogue copied from another Mac).
- **One server per catalogue.** `flock` on `.lock`; released by the kernel
  if the server dies.
- **A catalogue that does not open does not stop the server.** Missing
  folder, no manifest, another catalogue's manifest, locked, unknown name:
  the server runs on an empty stand-in under `~/.vurio/scratch/<pid>` and
  `Manager::status()` carries the problem and a sentence for the user. The UI
  (CAT-3) shows it and offers Locate / Open another / New. Nothing is created
  in a broken catalogue's place.
- **Recipes and the theme** read and write `app.db`.

## 4. CAT-2 — managing catalogues (server, done 2026-12-19)

`CatalogueService`: `ListCatalogues`, `GetCurrentCatalogue` (with the
problem, if any, and a one-time `notice`), `CreateCatalogue(name, parent)`,
`OpenCatalogue(id)`, `RenameCatalogue(id, name)`, `MoveCatalogue(id, parent)`,
`DeleteCatalogue(id)`, `LocateCatalogue(id, folder)`. Logic in
`Catalogue::Manager`; the service only marshals.

- **Switching restarts the server** (owner: ok). Every store, cache and
  scheduler is built on one database, so an action that changes which
  catalogue is open answers `restarting`, the server shuts down the usual
  way and `execv`s itself (`core/process_restart.hpp`): same pid, same launch
  group, same log, without the `--catalogue` it was started with. A server
  that is restarting refuses the pairing handshake, so a client that comes
  back early waits for the new one.
- Rename, move and delete of the *open* catalogue need its database closed:
  checked at once, recorded as `catalogue.pending` in `app.db` and carried
  out at the next start, before anything is opened. A pending action that
  fails then (the destination got taken, …) is reported once through
  `notice`. On another catalogue they run at once.
- **Renaming renames the folder** (owner: yes) and rewrites the manifest's name.
- Move is to `<parent>/<name>`: a rename within a volume, otherwise copy,
  compare file count and bytes, then remove.
- **Paths follow.** The catalogue database stores absolute paths. It records
  its own root (`catalogue.root`); when the catalogue is opened somewhere
  else (`Manager::rebase`), cache rows are rewritten and the catalogue's own
  locations (`vurio/`, `linked/`) are re-pointed with `changeMediaLocationPath`
  once the files service is up (`catalogue.root.previous`).
- Delete removes everything except `vurio/` when it holds photos (decision 9)
  and answers with that folder and the number of photos in it; an empty
  catalogue's folder goes entirely. A folder that is no longer this catalogue
  (manifest missing or another id) is never emptied, only taken off the list.
  A new catalogue may be created in a folder that holds nothing but `vurio/`.
- Locate checks the manifest id before accepting the folder, and takes the
  folder's name as the catalogue's when that name is free.

Worktrees of this repository share `~/.vurio/app.db` and the catalogues under
`~/Pictures/Vurio` (owner: ok). `VURIO_APP_HOME` isolates a run.

## 5. CAT-3 — Catalogue menu (UI, done 2026-12-19)

`CatalogueModel.swift`. New Catalogue…, Open ▸ (the list, ✓ on the open one),
Rename…, Move…, Show in Finder, Delete…. The open catalogue's name is shown
at the top of the sidebar's status area (the window has no title bar).

- When the server answers `restarting` the app `execv`s itself too: every
  view model was filled from the old catalogue. Same pid, so `restart` and
  the broker see one app that never left.
- At launch, when `GetCurrentCatalogue` reports a problem: an alert with
  Locate… (missing / not a catalogue / wrong catalogue), Open Another…,
  New Catalogue…, Quit.
- After deleting: "N imported photos remain in <folder>" with Show in Finder,
  said by the app that comes back (the deletion happens during the restart).

## 6. CAT-4 — adding to a catalogue (server, done 2026-12-19)

`AddToCatalogue(paths, link)` answers with counts (imported, linked, folders,
already there) and the lists of skipped and failed files. Logic in
`Catalogue::Importer`. The call is unary and returns when the copy is done;
no progress is streamed yet.

- **Import.** Every file of a supported type, in dropped folders too, is
  copied to `vurio/<day>/<name>`: the day from EXIF (`ExifReader`), else the
  file's creation date. A dropped folder's structure is not kept. The copy is
  written under a temporary name and moved in when its size matches
  (`copyfile`, which clones on APFS). A name already taken by the same content
  counts as already there; by other content, the new file becomes
  `name (2).ext`. "Already there" is judged within the day folder, not across
  the whole catalogue. `vurio/` is registered as a location at start and
  cannot be deregistered.
- **Link.** A file gets a symbolic link in `linked/`, registered as a
  location at the first link, so linked photos go through the ordinary scan
  and their edit files stay in the catalogue. The path the app shows for a
  linked photo is the link's. A folder is registered as a location.
- Hidden files and folders are left out; unsupported types are listed.

## 7. CAT-5 — drag and drop (UI, done 2026-12-19)

Files and folders dropped anywhere on the window (`CatalogueDropTarget`): one
alert with Import, Link and Cancel for the whole drop; afterwards a status
line, or an alert listing what was skipped or failed. In Settings the two
built-in locations read "Imported photos" and "Linked photos".

## 8. Not yet checked or built

- Run in the trial app 2026-12-27, on an isolated app home: drag and drop
  (Import copies into a day folder, Link adds the file where it lies, the
  dropped file untouched), the Delete confirmation (database and caches
  gone, the imported photo kept and named in the notice, the default
  opened) and the problem alert. Two faults were found and fixed: VU did
  not show a dropped photo until another tab was visited, and a catalogue
  whose database SQLite cannot read took the server down, where it is now
  refused as unusable with the alert saying so.
- A large import blocks one call without progress.
- Move across volumes is covered by code review only; tests move within one.
