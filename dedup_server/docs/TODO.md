# TODO

The project's task list. One line per task, newest first, each pointing at the
document that holds its detailed specification.

An AI agent picking up a task should read the linked design document end to end
before touching code — the line below is an index entry, not a specification.

Completed tasks move to Done as one-liners; their spec documents are deleted
(the full specifications remain available in git history).

---

## Unattended run

*Set up 2026-12-26 with the owner. An AI agent works through the
containers below without the owner present. The entries under Open stay
the specifications; this section says what is in the run, in what order,
on which branch, and how a session that starts cold carries on.*

### Rules

1. **One container, one branch, one pull request.** Each container is a
   branch cut from the latest `main`, worked in its own git worktree
   (`../vurio-worktrees/<branch>`), never in the main folder: another
   session may be working there. A container is merged before the next
   one that depends on it starts.
2. **Merging back.** Open a draft pull request at the first push and
   keep a checklist of the container's steps in its description. When
   the default cmake target builds, every unit test passes, the app
   builds and the app check (rule 4) is done, mark it ready and merge
   it (merge commit, not squash, so a step can be reverted alone). The
   description is the record for a later fix and holds: what was built;
   each decision the agent took on its own and why; how it was tested
   (test counts, what was done in the trial app, screenshots); what is
   left open or was not checked; anything that surprised.
3. **The todo moves with the code.** The container's last commit
   updates its entries under Open (built, date, what is open, or the
   move to Done) and its row in the run log below.
4. **Testing on real photographs.** The source for all testing is
   `/Users/vinaysharma/Pictures/Vurio/exports` (119 JPEGs, 215 MB, the
   owner's exported photographs, and the RAW files below). The folder is read only: nothing in
   it is ejected, edited, moved or written. Each container copies what
   it needs into a trial catalogue and runs a trial instance of the app
   and server on it (`VURIO_APP_HOME`), never the owner's library.
   The agent may drive the trial app (pointer, keyboard, screenshots)
   with the owner away. `exports/raw/` holds 88 RAW files (1.5 GB,
   added 2026-12-26: 18 ARW, 50 CR2, 10 DNG, 10 RAF, a random sample of
   the owner's archive spread over its folders; `SOURCES.tsv` there
   says where each came from). Those are the only RAW types in the
   archive, so NEF, ORF, RW2, CR3 and the rest are recorded as not
   checked, not skipped silently.
5. **Dependencies.** A new library, data set or model may be added only
   if it is open source and free of any licence fee; anything else only
   if its licence says in so many words that it may be shipped with the
   product. (Owner, 2026-12-26. Read by the agent as: copyleft such as
   LGPL is allowed when open and free; the licence and how it is linked
   go in the pull request.) When in doubt the task stops and the
   dependency is listed under "Needs the owner".
6. **When a container fails** (tests that cannot be made to pass, a
   question only the owner can answer, an app check that shows it
   wrong): push the branch unmerged, write in the pull request what
   failed and what was tried, mark the row "parked", and go on with the
   next container that does not depend on it.
7. **Stopping and resuming.** Commit and push after every step, with
   the pull request's checklist ticked, so that work lost to an
   exhausted quota is at most one step. A job on this Mac starts a
   session every hour that reads this section and continues; it does
   nothing while another run holds the lock
   (`~/.vurio-run.lock`, holding the session's process id; a lock whose
   process is gone is stale) or when no row is left to do. A session
   resumes so: take the first row of the run log that is neither merged
   nor parked; if its branch exists, read its pull request's checklist
   and `git log main..<branch>`, build, run the tests, and continue at
   the first step not ticked; if not, cut the branch and start.
8. **Outside the run.** Nothing listed under "Needs the owner" is
   designed or built. No force push, no rewriting of `main`, no change
   to the owner's catalogues or photographs.

### Containers, in order

| # | Branch | Holds | Depends on |
|---|---|---|---|
| 0 | `run/trial-harness` | A script that makes a trial catalogue from copies of the exports photographs (spread over several days, with duplicates among them), starts and stops a trial server and app on it, and takes a screenshot. A table of what the set covers (cameras, dates, GPS, sizes), so later containers know what they can check. | none |
| 1 | `run/verify-built` | Run in the trial app everything marked "built, not run": EJECT-FOLD-1, AUDIT-1's first part, EXPORT-1 (⇧⌘E, the two switches, real photographs and RAW files, the settings carry-over, the progress line), CAT-1..5's open points (drag and drop, delete confirmation, the "could not be opened" alert), CAP-1b's knob sliders, SPEC-1 1e. Fix what is found wrong; one commit per fix. | 0 |
| 2 | `eject-fold-manual` | EJECT-FOLD-2. | 1 |
| 3 | `audit-trail` | The rest of AUDIT-1: category ejects (errored, ignored) and purge, delete, export, edits, catalogue changes; a list in Settings to read the trail. Not the actor's identity (owner). | 2 |
| 4 | `strip-fill-width` | STRIP-1 (the window-resize item under Open, not the drag-to-resize work of 2026-09-19). | 0 |
| 5 | `offline-watcher` | OFFLINE-1 parts 1 and 2: the mount-table watcher that pushes changes, and the relink offer. Tested with a disk image mounted and unmounted. Not `web_ui`. | 0 |
| 6 | `api-spec-services` | SPEC-2 for the seven services not yet described (library, duplicates, catalogues, settings, pairing, config, media). | 3 |
| 7 | `pipe-fix-nested-lanes` | PIPE-FIX-1: reproduce, fix, tests, then the optimisation. | held, see below |
| 8 | `processing-pipe-optimization` (exists) | PIPE-OPT-1: the rest of step 1 (export path, stages logged), steps 5 and 6. Not step 7 (owner). | held, see below |
| 8a | `pipe-compile` | PIPE-COMPILE-1, its §11 steps in order: the chain compiled to merged operations, in linear light, one clip at the end. Changes the look of every edit (owner, 2026-12-26). | 7, 8 |
| 9 | `auto-tune` | AUTO-1: thresholds tuned on the exports photographs, the RAW files and on chains that already have edits; the multi-photo path exercised. | 0 |
| 10 | `cap-language` | CAP-1b's open parts: a condition that reads a parameter, a mark on a slider that follows a knob, choose-one branches, recipes calling recipes. SPEC-3's open part: the app shows a refused import with its reason and uses `features`. Each follows the SPEC-3 rules. | 8 |
| 11 | `cap-conditions` | CAP-1a's open parts that need no owner decision: a sharpness estimate; has sky, has people, subject area from the unstretched detector response, thresholds tried on the exports photographs. Not daylight or night, not indoor or outdoor. | 10 |
| 12 | `local-tone` | CATCHUP-1 (= CAP-1d local tone): shadows, highlights, whites, blacks, texture as chain tools. Designed by the agent; the design goes in the pull request. | 8 |
| 13 | `lut-and-icc` | CATCHUP-7's 3D LUT tool (`.cube` files) and CATCHUP-6's ICC profile embedded on export. Not the wide working space, soft proofing or HDR. | 12 |
| 14 | `lens-corrections` | CATCHUP-3: distortion, chromatic aberration, vignetting, from Lensfun profiles if rule 5 allows it as read, with manual sliders in any case. | 13 |

**Held, released 2026-12-26.** Containers 7 and 8 were held while
another session had steps 3 and 4 of PIPE-OPT-1 uncommitted on
`processing-pipe-optimization`. Both steps are now committed and on
`main`, so 7 and 8 take their turn in order. Rows 10 to 14 add
tools and so wait for 8, to build on the fused and cached pipeline
rather than be rewritten for it. Row 8a (added 2026-12-26) redefines
every tool's maths: rows 9 to 14 tune or add tools and so wait for 8a
as well, whatever their "Depends on" column says.

### Needs the owner (not in the run)

Each with what has to be said before it can be built.

- **An unlocked screen (found 2026-12-27, blocks every app check).**
  *2026-12-27: the owner unlocked the screen and gave the pointer;
  containers 0 and 7 were checked and merged. The screen locked again
  before container 8's check, so the point stands.*
  The Mac locks its screen when the owner leaves; a locked screen gives
  no picture of a window and takes no clicks, and the agent does not
  and must not get past the lock. Until the screen stays unlocked
  while the run works (the lock turned off for the run, or a second
  user session or machine kept for it), rule 2's app check cannot be
  done: containers are built, tested and pushed, and wait unmerged
  with "app check not done: screen locked" in their pull request.
  `scripts/trial.sh locked` tells (exit 3 when locked).

- **A session that may use the screen (found 2026-12-27, blocks every
  app check done by the hourly job).** A session started by the hourly
  job (launchd, `~/.vurio-run/hourly.sh`) gets no picture of the screen
  and cannot script or click a window, with the screen unlocked:
  `screencapture` answers "could not create image from display" and a
  System Events call never returns. The checks of containers 0, 5, 7
  and 8 were done from a session the owner had started. Read by the
  agent as: macOS gives Screen Recording, Accessibility and Automation
  to the program that starts the session, the owner's terminal has
  them and launchd's `zsh` does not; not confirmed, the agent cannot
  read the permission database and must not change it. To be done by
  the owner: grant those three to whatever starts the hourly session,
  or start the run from the terminal that has them. Until then the
  hourly sessions build, test and push, and every container waits
  unmerged at its app check, as with a locked screen.
  `scripts/trial.sh locked` on `run/verify-built` exits 4 in such a
  session (3 when locked, 0 when the app can be driven); on `main`
  the harness does not know this yet and `start` hangs for minutes, so
  ask `screencapture -x -R0,0,8,8 /tmp/probe.png` first.

- **AGENT-1: how an agent reaches a running Vurio (found 2026-12-27,
  API-FIX-1).** The spec now lets an agent write a recipe that fits, but
  the server takes one client and that is the app. To decide: whether an
  agent may work beside the app at all, and how (a second kind of client
  the server admits next to the app; a bridge inside the app; or files
  only, imported by the user); what it may do without asking (read,
  check a file, apply to a photograph, export, eject); and how the user
  sees and undoes what it did (the audit trail has an actor field).
- **AUTO-1: Auto and a look (found 2026-12-27, container 9).** Auto is
  specified as measuring "the photo as it looks now", so after a recipe
  it measured the look and undid it. The run made it hold back instead
  (no step of a kind the chain already sets before Auto's place), which
  leaves a photograph with "Cine Tungsten 800" on it with nothing for
  Auto to add. The other reading, not built because it changes what the
  button is specified to do: Auto corrects the photograph itself and its
  row goes in front of the look, under it. To be said: which of the two,
  and whether Auto may then move its row to the front of a chain.
  *Decided 2026-12-28 (owner): the second. Auto corrects the photograph
  itself and its row sits under the look, at the front of the chain. See
  AUTO-2, which builds it.*

- **SEARCH-1.** What is wrong with search today, with examples of
  queries and what they should have found.
- **EXPORT-2.** What to make faster or smaller: one photo, a day, the AI
  finishing, memory, file size.
- **HEAL-1 / CATCHUP-4.** Which model (and its licence), how a spot is
  marked, how the result sits in the chain.
- **RECIPE-AI-1.** Local or online model, and what the user gives it.
- **PLACE-3.** Provider order, coordinate precision, the consent
  surface, who owns the consent flag (deferred by the owner
  2026-09-19).
- **PIPE-OPT-1 step 7 (GPU).** Go or no go after the numbers from steps
  2 to 6, on both floor machines.
- **LAYER-1 / LAYER-2, CAP-1c.** The benchmark on both hardware targets
  and the choice of models.
- **VIDEO-1, PORT-1, RAW-LOOK.** Not designed; PORT-1 also needs
  machines the run does not have.
- **CATCHUP-2** (how the masks compare in use), **CATCHUP-5, 8 to 12.**
- **AUDIT-1:** a real device or user identity for the actor.
- **EXPORT-1's unconfirmed readings:** DPI as a tag only; "above the
  duplicate threshold" read as distance above the IDENTICAL slider;
  whether day and search buttons should export a selection.
- **CAP-1a:** daylight or night (the capture time has no time zone),
  indoor or outdoor (needs a classifier).

### Run log

One row per container; the agent keeps it current (rule 3).

**2026-12-27, later: the parked rows are merged.** Rows 2, 4, 9, 10 and
12 were checked in the trial app by the owner's interactive session and
merged. Free to start: 3 (audit trail), 11 (conditions) and 13 (LUT and
ICC); 6 waits for 3, 14 for 13. Each still ends at an app check, which a
session started by the hourly job cannot do (see "Needs the owner"), so
it will park there as before.

**2026-12-27, afternoon: rows 3, 11 and 13 are merged** (#114, #115,
#116), each after its app check by the owner's interactive session.
Free to start: 6 (API specs) and 14 (lens corrections), the last two
rows. Each still ends at an app check, which a session started by the
hourly job cannot do (see "Needs the owner"), so it will park there.

**2026-12-27, later: rows 6 and 14 are merged** (#117, #118). Every
row of the run is merged; a session started by the hourly job reads
this and ends. What the run left open is in each entry's "Open" lines
and under API-FIX-1.

**2026-12-27, end: the hourly job is removed** at the owner's word (the
launch agent `com.vurio.unattended-run` and `~/.vurio-run/hourly.sh`;
its logs stay in `~/.vurio-run/logs`). Rule 7's "a job on this Mac
starts a session every hour" no longer holds: a new run needs the job
installed again, or a session started by hand.

| # | Branch | State | Pull request | Note |
|---|---|---|---|---|
| 0 | `run/trial-harness` | merged | #101 | Merged 2026-12-27. Checked in the trial app with the screen unlocked: the window is placed, a screenshot is taken, a double-click opens a RAW file in the viewer, a click adds a tool, the drag helper moves a slider, the scroll helper scrolls the library; stop leaves nothing running. |
| 1 | `run/verify-built` | merged | #107 | Merged 2026-12-27 by the owner's interactive session, which has the screen. Every check in the row passed in the trial app on copies of real photographs; the checklist and what each showed are in #107. Five faults found and fixed, one commit each: the trial's export folder, VU not showing a dropped photo, a damaged catalogue database taking the server down, ⌘A in a text field selecting the strip, and `source.iso` and the other camera facts never reaching a condition. Not run: "Only if" on a branch. Rows 2, 3 and 6 are free to start. |
| 2 | `eject-fold-manual` | merged | #110 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in: 959 unit tests pass, the app builds. App check in the trial app on copies of real photographs, all seven steps of #110: three ejects folded by the slim control; a fourth beside the tile; the unfold button on the tile (tile stays red under it); fold and unfold capsules in the viewer; VU showing the viewer's fold with no reload; the delay at 0 with its message; folding off (fold by hand works, unfold stays); nothing during a search. Not seen: the selection jump when a fold hides the photo in view (unit tests only). Row 3 is free to start. |
| 3 | `audit-trail` | merged | #114 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in: 982 unit tests pass, the app builds. App check in the trial app, all six steps of the pull request passed: Settings › Audit Trail opens and "Catalogues" shows the catalogue created; an eject, a restore, a rotation, its undo and an export give five rows, newest first, with local times and "this Mac"; the filter lists only the kinds present and narrows the list; a catalogue created, renamed and deleted shows its rows; with 125 rows "Show older" continues to the first event; in a narrow window paths shorten in the middle. Not run in the app: errored and ignored ejects, a location moved, a missing file located. Seen and left: no row for the switch back to the default after the open catalogue is deleted; a renamed catalogue lists its import folder again under the old path (on main too). |
| 4 | `strip-fill-width` | merged | #108 | Merged 2026-12-27 by the owner's interactive session, which has the screen. No change to the app or the server: six tests that hold the rows to the list's width through a resize. App check in the trial app: the window dragged by its corner narrower (1027) and wider (1633) on VU, the sidebar hidden and shown, BINNED wide and narrow (1092); the cards reached the right edge each time, screenshots looked at. No fault seen. |
| 5 | `offline-watcher` | merged | #106 | Merged 2026-12-27. Checked in the trial app: a disk image registered as a location, unmounted, mounted again under another name; the probe found 6 of 6, the prompt appeared, Relink moved the location. Fixed on the way: the app opened the event stream only when a picture had to wait. Not seen: a tile changing state when the drive goes (that path is the app's own, older, mount notification). |
| 6 | `api-spec-services` | merged | #117 | Merged 2026-12-27 by the owner's interactive session. The seven services not yet described are described from their handlers (431 descriptions); `spec/api/v1/reference.md` and `api.lock.json` cover all ten services, 93 calls and 141 messages, and enums with their values; `ApiSpecTest` names every service and refuses an enum value removed or renamed. 995 unit tests pass. The app's generated client code was regenerated (comments only); app check: the trial app built at the commit pairs with its server, lists the days and opens a photograph with its chain. Faults seen while reading the handlers are listed under API-FIX-1, none fixed, none confirmed by running. |
| 7 | `pipe-fix-nested-lanes` | merged | #103 | Merged 2026-12-27. Checked in the trial app on a RAW sunset: a sky lane, a split inside it, a linear-gradient lane, exposure +2.35. The picture brightens only the gradient inside the sky; solo shows grey outside the sky; the overlay tints only that part; the inner lane's thumbnail is bright only there. |
| 8 | `processing-pipe-optimization` | merged | #105 | Merged 2026-12-27. Checked in the trial app on a RAW file: the picture follows a slow drag of the exposure slider and is sharp at rest. Not seen: the drag size stepping along its ladder (nothing in the app shows it), and an export's timing line (unit test only). Not done: visible-region rendering, showing the stages in the app. |
| 8a | `pipe-compile` | merged | #109 | Merged 2026-12-27 by the owner's interactive session. §11 steps 1 to 8 built; 954 unit tests pass. Measured against §12: first of six colour steps dragged 4.6 ms a tick at 2560 (was 7.4), no benchmark chain more than 10 % slower, export and preview within one level, packaged recipes within 3.6 levels of the old engine on 119 photographs. Checked on the trial catalogue: each packaged recipe on ten photographs and five RAW files (server renders, contact sheets), then in the trial app on a RAW file: a three-lane split, each of the four recipes clicked on, a recipe knob dragged, an export with ⇧⌘E written to the trial's export folder. One fault found there and fixed: an export with lanes and a size limit failed. Not done: formulas for the spatial tools in `rendering.md`. |
| 9 | `auto-tune` | merged | #111 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in: 967 unit tests pass, the app builds. App check in the trial app, all six steps of #111, on copies of the photographs it names: the lawn, Auto twice, the dark-room DNG, Auto after each of two recipes, a strip selection with two unopened RAF files, a black frame. Seen and left: Auto's messages are behind the viewer (the status bar); an Adobe RGB JPEG changes colour as soon as any chain renders it (noted under CATCHUP-6); VU kept three JPEGs under the import day after the viewer showed their capture days. The question about Auto and a look stays under "Needs the owner". Rows that waited for none of this are unchanged. |
| 10 | `cap-language` | merged | #112 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in: 973 unit tests pass, the app builds. App check in the trial app on copies of real photographs: the example file and a file needing a later Vurio imported together (the result names each file, the refused one marked "newer" with its reason in full); "Finish by light" applied, its steps shown (the called recipe's two steps, one branch of three chosen, the vignette off at 0.5); the Look knob dragged to 0.9 and back to 0.2 (the vignette on and off, the saturation following); the dial mark on the saturation slider names the knob and offers "Stop following"; the condition editor shows `params.look > 0.5`, its answer, and lists `params.look` with its value. Not seen: the "Dark scene" branch (no dark photograph in the set), a file from a later minor version. Row 11 is free to start. |
| 11 | `cap-conditions` | merged | #115 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in: 985 unit tests pass, the app builds. App check in the trial app: the condition editor lists `scene.sharpness`, `content.sky`, `content.people` and `content.subject` with numbers (zebras under an open sky: 1, 0.31, 0, 0.08; an indoor RAW with two people and a mural of a sky: 0.82, 0, 0.10, 0.06); a step with `content.sky > 0.02` reads "True for this photo" on the first and, applied from a saved recipe to the second, is switched off with "False for this photo, so the step is off" while the recipe's other step is on. Seen and left: a recipe whose only step is switched off leaves no row in the chain, so applying it looks as if nothing happened. Not built, as the row says: daylight or night, indoor or outdoor (owner). |
| 12 | `local-tone` | merged | #113 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in (the generated schema regenerated to settle a conflict with row 10): 977 unit tests pass, the app builds. App check in the trial app on copies of real photographs: both tools are in the catalogue, their sliders work and the picture follows a drag. One fault found and fixed before the merge: Texture at +0.8 left a pale halo around dark hair against a sky; what it adds is now also divided by how much of the band there is around the pixel, the formula in `rendering.md`, the two Texture vectors and the unit test follow, and the halo was seen gone in the app. Row 13 is free to start. |
| 13 | `lut-and-icc` | merged | #116 | Merged 2026-12-27 by the owner's interactive session, which has the screen. After main was merged in (three conflicts with #114 and #115 in the build lists and the recipes service, both sides kept): 995 unit tests pass, the app builds. App check in the trial app: a "3D LUT" step added, a 17-point `.cube` file added from its menu, the picture takes the look, half strength halves it, an export carries the look and the profile "sRGB IEC61966-2.1", the table removed shows "Missing table" with its line of explanation. A fault found and fixed before the merge: after a removal the viewer, the tiles and the stored full-size renders kept the look (a chain's revision came from its settings alone). Now a missing table is part of the revision, the library reports an add or a remove, the saved chains naming the table are re-keyed and published, and the viewer follows; seen in the app both ways, removal and adding back, within three seconds, on VU as well. Not checked: the profile in Preview's inspector (read with `sips` and ImageMagick instead), HEIC, WebP and AVIF exports from the app (unit tests and the trial server cover them). |
| 14 | `lens-corrections` | merged | #118 | Merged 2026-12-27 by the owner's interactive session. A geometry tool `lens` (distortion, colour fringes, vignetting, from ten numbers; rendering.md §6, vectors `lens/a`, `lens/b`), the call `AdjustmentsService.LensProfile`, and a Profile row with Find and a lens chooser in the app. Dependency under rule 5: the Lensfun 0.3.4 database, CC BY-SA 3.0, embedded as `assets/lens_profiles/lensfun.json` with its credit in the README beside it; the Lensfun library is not used. 1,002 unit tests pass. App check on RAW copies: a Sony RX100 VI file is straightened and its corners filled, in the viewer and a full-size export; a Fujifilm file is matched by lens name; an EOS 20D file, which names no lens, offers 92 and takes the one chosen; restart, undo and redo. Fixed on the way: fine sliders read "+0.00"; a lens in the data for two sensor sizes gave distortion only. Open: defringe, a credit page in the app, camera-corrected JPEGs, masks under the step. |

---

## Open


- **PATH-1 — the file's path at the top of the viewer opens Finder or
  copies itself.**
  *Added 2026-12-31 (owner). Not started.*
  The full path shown at the top of the viewer reads as plain text
  until the pointer is over it, when it becomes a button. A click
  opens a Finder window with the file selected. A right click copies
  the path to the clipboard and does nothing else: no menu, no Finder.
  To decide while building: how the copy is acknowledged, since
  nothing else happens (a brief "Copied" in place of the path is the
  proposal); what a click does when the file cannot be reached (a
  disconnected drive: the proposal is to say so and open nothing);
  which path is used for a photograph that has been relinked or
  ejected (the one the file is at now).
  Sits beside INFO-1, whose button goes next to the same file name.
  Done when hovering the path shows it as a button, a click selects
  the file in Finder, a right click leaves the path on the clipboard
  and opens nothing, and an unreachable file is handled without an
  empty Finder window.

- **INFO-1 — an info button in the viewer that calls out facts about
  the photograph.**
  *Added 2026-12-31 (owner). Not started.*
  Next to the file name at the top of the viewer, an info button. A
  click opens a callout: field names on the left, their values on the
  right. Which fields are shown is the user's choice. At the bottom of
  the callout a searchable dropdown lists the fields not yet shown, and
  picking one adds it as the next row. The same list of fields can be
  set on the Settings page.
  To decide first: the default set. Proposed, to be checked against
  what the server can already answer per file: file name and folder;
  date taken; pixel size and megapixels; file size and type; camera;
  lens; focal length; aperture; shutter speed; ISO; place, when the
  file has one. Offered in the dropdown but not shown by default:
  exposure compensation, flash, white balance, metering, colour space,
  GPS coordinates and altitude, orientation, software, date imported,
  date modified, duplicate group, people, rating or bin state, whether
  the photograph is edited and with which recipes.
  Also to decide: whether a field with no value for this photograph is
  hidden or shown empty; whether rows can be removed and reordered in
  the callout itself or only in Settings; whether the callout stays
  open while stepping through photographs; whether a value can be
  copied or clicked to search for it.
  Done when the button opens the callout on any photograph, the
  default set shows without set-up, a field added in the callout or in
  Settings is there on the next photograph and after a restart, and
  the two places agree.

- **PREVIEW-1 — a RAW photograph looks the same at every size.**
  *Added 2026-12-31 (owner). Approach proposed, not decided; nothing
  measured yet.*
  A RAW file's thumbnail and preview are the camera's embedded JPEG
  whenever it is large enough (`image_magick_transcoder.cpp`,
  `raw_embedded_extractor.cpp`), with the camera's own look. The full
  size picture is Vurio's develop of the sensor data
  (`raw_demosaic_renderer.cpp`). So the picture changes its look when
  the full size takes the preview's place, for example on a zoom. That
  is inconsistent: every picture Vurio shows of a RAW should be Vurio's
  develop.
  Proposed by the owner: develop a RAW's preview at import while the
  cache has room; when the cache is full, develop on a request from the
  app and let the usual purge make room for it.
  Refinements proposed with it (2026-12-31), to be confirmed:
  (1) thumbnails are small, so every RAW gets a developed thumbnail at
  import and it is never purged, so the grid has one look throughout;
  (2) import fills only free space and never purges, a request from the
  app may purge; (3) while a preview is being developed the app shows
  the developed thumbnail enlarged, never the embedded JPEG, so only
  the sharpness changes; (4) the preview and thumbnail come from one
  develop at half size (LibRaw `half_size`) when half the sensor still
  covers the preview, the full develop otherwise; (5) the analysis
  (CLIP, duplicates, faces) keeps reading what it reads today.
  To measure first, on the trial RAW copies of each camera: the time of
  a half-size and a full develop, the size of a developed preview, and
  how far the half-size and the full develop differ once both are
  scaled to the preview. The owner's library has about 51,000 RAW
  files and its three caches are at their limits, so the numbers decide
  how much is done at import and what the limits should be.
  Known cost: Vurio's develop is plainer than the camera's JPEG (film
  simulations above all); RAW-LOOK is the entry for reading the
  camera's settings. Related: PIPE-OPT-RAW-1, FULLRES-1 (an edit's
  frames and masks already stand on the develop).
  Done when no picture of a RAW in the app comes from the embedded
  JPEG, a zoom changes sharpness only, and the numbers are written
  here.
  *Measured 2026-12-31* (LibRaw, one thread, files on the internal
  disk; unpack plus develop): X-T4 26 MP X-Trans, full 1.4 s, half size
  0.13 s; RX100 VI 20 MP, full 0.25 s, half 0.07 s; EOS 20D 8 MP, full
  0.2 s, half 0.1 s; X-Pro1 16 MP, full 1.0 s, half 0.06 s. Scaled to
  the preview, half size and full differ by under 1.5 levels of 255 in
  mean colour. Looked at: half size is clean on the Bayer files; on
  X-Trans it leaves coloured speckle (a 2x2 cell of its pattern does
  not hold all three colours), which goes once the picture is reduced
  to half again. LibRaw has no quicker X-Trans develop (its one-pass
  setting took as long). A developed preview is 0.4 to 1.3 MB.
  *Built 2026-12-31, not yet merged.* (a) `RawDemosaicRenderer::
  renderPreviewToFile`: the develop the full-size picture uses, at half
  size on a Bayer sensor when half the sensor is within 5% of the
  picture asked for, on X-Trans only for a picture half that again or
  smaller (tiles), full otherwise (an X-Trans preview). Thumbnails
  (`thumbnail_generator.cpp`) and previews
  (`image_magick_transcoder.cpp`) of a RAW come from it; the embedded
  JPEG is the fallback when LibRaw cannot develop the file. (b) Import
  develops one preview per RAW and makes the thumbnail from it; the
  preview is kept only when the preview cache has free space
  (`DiskCache::hasRoomFor`), for large JPEGs too; a request from the
  app develops and evicts as before. (c) The analysis reads the
  embedded JPEG as before (`raw_from_embedded`), so embeddings,
  duplicate matches against the camera's JPEG and faces do not shift.
  (d) At each start, in the background, thumbnails and previews of RAW
  files made before this build first opened the catalogue are removed
  when their file can be reached
  (`ThumbnailCacheOps::retireEmbeddedRawPictures`, mark in
  `user_settings`), and made again when asked for.
  Dropped from the refinements: "a RAW's thumbnail is never purged".
  Every way to a thumbnail now develops, so a purged one comes back
  with the same look; only the time differs.
  Seen on a trial catalogue with 14 RAW copies (X-T4, RX100 VI, EOS
  20D, DNG): all imported; thumbnail, preview and full develop of
  three of them have the same mean colour to within one level and the
  preview differs from the full develop by RMSE 0.015 to 0.049, where
  the embedded JPEG is far off (X-T4: 44,64,45 against 114,150,80); in
  the app the tiles show the develop and the viewer's picture has the
  same colour one second after opening and eight seconds after.
  1,045 unit tests pass (the one failure, ExportTest.AiFinishing, is on
  main too). Not run: import with the preview cache full; the retiring
  on a real library (the owner's has about 51,000 RAW files, most on a
  network drive: the first start looks for each and the tiles are then
  developed as the grid asks for them, X-Trans tiles at 0.13 s, the
  rest quicker); a file LibRaw cannot develop.
  *Owner, 2026-12-31:* the change of look and the cost of the first
  start on the full library are both accepted.
  Seen, and accepted by the owner: the develop is plainer than the
  camera's JPEG and now every tile shows it. The X-T4 file is much
  brighter and greener than its film simulation; the RX100 file shows
  the lens's dark corners and distortion that the camera's JPEG had
  corrected and cropped away (the Lens tool and Auto correct them, the
  bare develop does not). RAW-LOOK and a default lens correction are
  the entries that would close that gap.

- **MENUBAR-1 — the server in the Mac's menu bar.** *Added 2026-12-30
  (asked for by the owner). Not designed yet.*
  The server shows in the menu bar as the concentric progress rings the
  app has in its status bar: the dot (online, offline, paused), the
  duplicate finding ring and, outside it, the face scan ring
  (`VurioApp.swift`). Clicking it shows the server's details as the
  app's callout does when the rings are clicked there, and offers to
  pause and resume background processing (`PauseProcessing`,
  `ResumeProcessing`, as the centre of the app's rings does today).
  To decide first: whether the item belongs to the app or outlives its
  window (the server takes one client, the app, so an item that stays
  when the app quits needs its own way to reach the server, see
  AGENT-1); whether the rings keep their colours in the menu bar or
  follow its one-colour style; and whether the app's own rings stay.
  To build: one view for the rings and one for the details, used by
  both places, so the two cannot drift apart; the item's state follows
  the same status the app already receives.
  Done when the menu bar rings move with the app's during a scan, the
  details match the app's callout, and a pause made in either place
  shows in the other.
  *Built 2026-12-30, first version.* Taken as read, to be confirmed by
  the owner: the item belongs to the app (it is there while the app
  runs, window open or not, and goes when the app quits; no second
  client); the app's own rings stay.
  *Changed 2026-12-30 (owner), to follow Apple's guidance for menu bar
  items:* the icon is a template image, one colour, 18pt, no glow
  (`ServerRingsGlyph`): the logo's "V" in place of the dot (owner: a
  lone dot reads as a record button), filling the icon while nothing
  runs and stepping inside the rings when one does; dimmed and struck
  through offline; the pause mark when paused; each ring over a faint
  track of its circle.
  The panel keeps its colours. Settings › Advanced › Menu Bar shows or
  hides the item (`showMenuBarItem`, on by default). Seen in a trial
  app: the V alone, the V inside both rings, the pause mark, and no
  item when the setting is off at launch. Not seen: the switch clicked
  in Settings, the offline mark.
  `ServerRings.swift` holds one view for the rings and one for the
  details, used by the status bar, the callout and the menu bar; the
  menu bar's picture is the rings view rendered to an image each time
  its reading changes. The status poller moved from the window to the
  app, so the item is fed with the window closed. Seen in a trial app:
  the dot; both rings moving during a first scan, in the menu bar and in
  the panel; the panel's details; a pause made in the panel showing as
  the pause mark in the menu bar and in the app; a resume made on the
  app's dot showing in the menu bar. Not seen: the item with the window
  closed, the offline state, a light menu bar.

- **AUTO-2 status: complete 2026-12-28, except what needs a screen.**
  *Auto reads the photograph and its sky, skin and subject, and places a
  group named Auto at the front of the chain, under any look: white
  balance, Dehaze (haze read off the ground only), levels, contrast,
  Shadows & Highlights, one split with lanes for the sky, the skin (only
  where a face was found) and the subject, saturation, denoise, sharpen.
  Each step is tried on the working copy, measured again, halved once and
  then dropped when it did not help. Every step and every lane carries its
  reason, shown under its row; the group's inspector lists "What Auto saw"
  and has the one Auto slider (0 to 1.5, parameter `auto`; a lane fades in
  with it). Lens corrections and a straighten go in front, outside the
  group, marked as Auto's: a second Auto takes back the ones nobody has
  changed and leaves a changed one alone.*
  *In the app (owner, 2026-12-28): Auto reads as a recipe made for the
  photograph, so the reasons and "What Auto saw" are kept in the document
  but not shown (`defaults write <app> autoShowsReasons -bool YES` shows
  them, for debugging). Its look goes up at once on the picture on screen
  and the full size takes its place when rendered, as after a slider. Not
  yet seen on screen.*
  *Denoise (owner, 2026-12-28: "too aggressive, destroys texture"): the
  Denoise tool has a third setting, Keep detail, which puts brightness
  back where the picture has texture and leaves only flat areas smoothed
  (rendering.md); at 0 the tool is as it was. Auto uses 0.85 with a
  lighter brightness amount. Compared on crops of four noisy trial copies
  (leaves, an arm and a dotted shirt, koala fur, a night sky). Still true:
  Auto decides "noisy" from the ISO alone when the file has one, so a file
  already denoised elsewhere is denoised again; measuring the noise in the
  picture needs the full-size pixels and is not done.*
  *Scene kinds: sunset, night, fog, snow and indoor are decided from the
  stored CLIP embedding against a pair of sentences each
  (`SceneKindService`). A sunset keeps its warmth, a lamp-lit room half of
  it, a night scene the colour of its lights and its darkness; fog and
  snow keep their veil and their white sky.*
  *Readings as conditions: `scene.haze`, `scene.range`, `scene.tilt`,
  `content.sky_brightness`, `content.sky_highlights`,
  `content.ground_brightness`, `content.subject_brightness`,
  `content.skin`, `content.skin_brightness` and the five kinds, measured
  once per photograph when a condition reads one.*
  *Spec: `spec/pipeline/v1/auto.md` (readings, kinds with their sentences
  and margins, every row with its thresholds, the group, the parameter,
  the geometry marks) and `auto_conformance.json` (17 pictures with the
  readings and plan each must give; regenerate with
  `VURIO_UPDATE_AUTO_VECTORS=1 --gtest_filter='AutoConformance.*'`, only
  before they are published). Ten condition cases appended to
  `conformance.json`.*
  *Checked: the whole unit suite (1028 pass) including tests for each row
  firing and not firing, a step dropped by the verify, Auto's place under
  a look and behind a crop, a second Auto, its geometry, and a recipe
  saved from a chain with Auto in it. All 123 exported JPEGs and 88 RAW
  files (copies, on the trial server) looked at before and after on
  contact sheets, twice; the second look led to two changes (a sky a
  quarter or more clipped is left alone, where it had been turned grey;
  night gets no white balance). First Auto on a photograph, with the Mac
  in Low Power Mode: JPEG 1.2 s median, 3.1 s at most; RAW 2.5 s median,
  11.7 s at most, most of it the develop. So the 2 s aim is met for JPEG
  and not for a RAW that has not been developed yet.*
  *Not proven: (1) the fog and snow margins: the photographs have neither,
  so the margins only keep everything out; (2) the straighten: 26
  photographs gave a tilt and none has a level horizon to check against
  (hills, treelines), so it fired on none and is untested on a real tilted
  sea or plain; (3) the vectors do not cover the skin lane, contrast,
  saturation or geometry; (4) on screen, only the first build was seen:
  the lane reasons and the slider past 1 have not been looked at in the
  app.*
- **AUTO-2: an Auto that looks at the photograph and picks from a palette
  of tools (owner, 2026-12-28).** Today's Auto (AUTO-1) measures the
  whole picture and adds up to six whole-picture steps (denoise, white
  balance, levels, contrast, saturation, sharpen). AUTO-2 makes it
  diagnose the photograph, region by region, and answer each thing it
  finds with the tool that corrects it, masked lanes and geometry
  included. Local, deterministic, no model beyond the ones already
  shipped; the same photograph gives the same row.

  *Owner decisions (2026-12-28):*
  1. *Auto may add masked lanes (sky, skin, subject).*
  2. *Auto may straighten a tilted horizon and apply lens corrections,
     each as its own step that is easy to remove.*
  3. *On a photograph that already has a look, Auto corrects the
     photograph itself: its row goes at the front of the chain, under
     the look, and it measures the picture without the look (this
     settles the AUTO-1 question under "Needs the owner").*
  4. *Auto places a pipeline of tools like a recipe, with one unified
     "Auto" slider that drives every step together.*

  *1. Diagnose: the readings.* Computed on the preview-size picture
  (long side 1280) of the photograph as it is before Auto's row: the
  source, with any geometry already in the chain, without the look.
  Each is a number with a stated range, kept beside the scene signals
  that exist (brightness, light colour, noise, clipped highlights,
  sharpness, monochrome, EXIF) and exposed the same way, so that "Only
  if" and drivers can follow them too.
  - Whole frame, new: haze (from the dark channel Dehaze already
    computes, with local contrast); clipped shadows; tilt (the horizon
    or the dominant near-level lines, in degrees, with a confidence);
    colourfulness; dynamic range (the spread between the 1st and 99th
    percentile of light).
  - Per region, new: for each detected mask (sky, skin, subject) and
    for what is left over, its share of the frame, brightness, clipped
    highlights and shadows, cast and colourfulness. A region under 3% of
    the frame gives no readings.
  - Scene kind, from the CLIP embedding every photograph already has,
    scored against a fixed list of text prompts (portrait, landscape,
    night, snow, sunset or sunrise, backlit, indoor, fog). It never
    solves a parameter; it only moves targets and switches steps off (a
    sunset keeps its warmth, fog keeps its haze, night keeps its dark).

  *2. The palette: each tool says when it applies.* A table, in code and
  in the spec, of one row per step Auto can add: the reading it answers,
  the value at which it starts, how its parameters are solved from the
  reading, and the most it may do. First palette:
  - Lens corrections: when the lens is known to the lens data.
  - Straighten: tilt between 0.5 and 5 degrees with good confidence.
  - Denoise, white balance, levels, contrast, saturation, sharpen: as
    AUTO-1, their thresholds kept.
  - Dehaze: haze above its start, in proportion; off for fog and night.
  - Shadows & Highlights: a subject or the leftover region much darker
    than the frame (backlit), or clipped shadows with a wide range.
  - A sky lane (exposure down, highlights down): sky clipped or far
    brighter than the rest.
  - A skin lane (gentle exposure and warmth): skin plainly under or
    off-colour against the frame.
  - A subject lane (exposure up): subject darker than its surroundings.
  A tool not in the table is never added by Auto.

  *3. Plan, apply, verify.* The steps whose row fires are ordered
  (geometry, denoise, white balance, tone, local lanes, colour,
  sharpen) and applied one at a time on the preview. After each, its
  own reading is measured again: a step that did not move its reading
  toward the target, or that pushed another reading past its own start
  (more clipping, a new cast), is halved once and then dropped. A
  photograph where nothing fires gets no row and a message that says
  so.

  *4. What the user sees: a pipeline like a recipe, with one slider
  (owner, 2026-12-28).* Auto places the tools it chose as a pipeline in
  the chain, in the form an applied recipe has: one "Auto" group whose
  steps are ordinary tools and lanes, each open to be looked at, changed,
  muted or removed like a recipe's steps. Pressing Auto again replaces
  the group. The group has exactly one parameter, "Auto", built as a
  recipe parameter (CAP-1b): every value Auto solved follows it, and its
  slider is the only control shown under the group until a step is
  opened. At 0 every step is at its neutral value and the picture is the
  uncorrected one; at 1 (the default) every step is at what Auto solved;
  up to 1.5 pushes each proportionally further, never past a tool's own
  limit. A lane's merge strength follows it as well. Geometry steps are
  not scaled, only on or off. A step whose value the user changes by
  hand stops following the slider, as in a recipe. Each step carries a
  one-line reason from its reading ("sky 14% clipped", "tilted 1.8°"),
  shown under the step, and the readings are listed in a small "What
  Auto saw" disclosure on the group.

  *5. Where the row goes.* At the front of the chain, after any geometry
  already there and before everything else; a chain that has a look
  keeps it on top. Auto's own Straighten and lens steps join the
  chain's geometry, not the row, so the row can be removed without the
  frame jumping, and they are removed with their own buttons.

  *Done when:* the readings, the palette table and the scene prompts are
  in the pipeline spec with conformance vectors; on the 119 exported
  photographs and the 88 RAW files every result is looked at before and
  after on contact sheets, with no photograph made worse than AUTO-1
  left it and the hazy, backlit, blown-sky and tilted ones visibly
  better; Auto on one photograph takes under 2 s on the floor machine
  with the masks not yet cached; the multi-photo path works; unit tests
  cover each palette row firing and not firing, the verify step
  dropping a step, and the row's place in a chain with a look.

  *Out of scope:* a learned model that proposes edits (RECIPE-AI-1 is
  the place; it would read the same readings), healing, cropping to a
  composition.
- **PIPE-OPT-RAW-1 — the pipeline is quick on RAW photographs.** *Added
  2026-12-27 (asked for by the owner). Not measured or designed yet.*
  Editing a RAW photograph is slower than editing a JPEG; make the
  processing pipeline perform well on RAW files.
  To measure first, with the stage timings PIPE-OPT-1 added, on RAW
  copies in a trial catalogue: how long the develop (decode, demosaic,
  colour) takes against the chain itself; whether the developed picture
  is kept between slider moves, between photographs and between
  sessions, or developed again; what a first preview costs when a RAW
  is opened; and how full size and export compare.
  Likely directions, to confirm against the numbers: keep the developed
  picture in the session and on disk keyed by the file and the develop
  settings; develop at preview size (half-size demosaic) for the
  interactive frame and at full size only for full resolution and
  export; show the embedded JPEG at once while the develop runs.
  Done when the numbers before and after are written here and a slider
  move on a RAW feels the same as on a JPEG of the same size.
  *Measured 2026-12-27* on a 26 megapixel Fuji RAF (6246x4170) with a
  nine step chain (auto recipe, dehaze, brightness, white balance,
  colour mixer, a sky lane holding a linear gradient lane with shadows
  and highlights and exposure), on a copy in a trial catalogue:
  the interactive preview is quick (107 ms at 1280, 1.2 s cold at 2560,
  6 to 170 ms when only the last step changes); the full size render
  after every slider release took 18.2 s, of which dehaze 12.8 s. Dehaze
  is fixed (`minOverEllipse`, same pixels): the render is now 4.4 s:
  RAW develop 2.2 s, dehaze 0.85 s, sky lane 0.75 s (its mask 0.5 s),
  colour mixer 0.5 s, the rest 0.2 s.
  Those numbers are an export's. *Corrected 2026-12-27:* the viewer's
  own full size render does not develop again: the developed original
  is already kept in the full size store (a JPEG at quality 95) and
  every look of the photograph is rendered on it; reading it back costs
  0.11 s and encoding the result 0.06 s. Measured through the viewer's
  path, a small change to this chain is at full size 3.6 to 4.2 s after
  the dehaze fix, nearly all of it the chain. Only an export develops
  the RAW each time (2.2 s), once per exported file, on purpose: it
  renders from the sensor data, not from the stored JPEG.
  What is left, largest first: (1) the chain itself at full size:
  dehaze 0.85 s, the sky lane 0.75 s, colour mixer 0.5 s. (2) Every slider release
  starts a full size render and a new thumbnail; a short wait before
  starting, so that a run of small changes renders once, would save
  most of them. (3) The sidecar carries the whole undo history (59
  steps, 285 KB for this photograph) and is rewritten whole on every
  commit, onto the photograph's own drive: slow on a network share.
  (4) Colour mixer and the mask's resize are single threaded.

- **MASK-FIX-1 — a detected mask is the same before and after it is
  read back.** *Found 2026-12-27 while measuring PIPE-OPT-RAW-1.* A
  detected mask (sky, people) is used as computed, in floating point,
  until the server restarts, and from then on as read back from its 8
  bit PNG. The two full size renders of one unchanged edit differed in
  0.04% of pixels by up to 6 levels of 255. To fix: use the stored form
  from the start (round the mask through the same 8 bits when it is
  computed), or store it losslessly. Done when a render before a
  restart and one after are the same bytes, with a test.
  *Built 2026-12-28: a detected mask is rounded through its 8 bits when
  it is computed, so memory and disk hold the same mask. Checked on the
  trial server with the 26 MP RAF and its sky lane: a full-size PNG
  export with a fresh mask and one after a restart are the same bytes
  (they differed in 9,574 pixels before). Unit test
  `ServiceFixture.AMaskIsTheSameBeforeAndAfterItIsReadBack`; 1015 unit
  tests pass.*

- **STATE-1 — the app comes back where it was left.** *Added 2026-12-27
  (asked for by the owner). Decided and built 2026-12-29 on branch
  `state-restore`; run in the trial app the same day.* Vurio
  remembers the last state of the application and returns to it on the
  next start.

  *Owner decisions (2026-12-29):*
  1. *State is what the app looks like before it is closed: how far VU
     and BINNED are scrolled, which photograph is open in the viewer,
     whether Settings is open and which of its sections are open.*
  2. *Also restored: the open tab; a search with its filters, run again,
     with the place in its results and the photo opened from them; the
     window's size and position; the adjustments panel (the expanded
     tool, the selected step, its scroll position); the selected tiles
     on VU and in the strip; the viewer's zoom and pan.*
  3. *Not restored: the People tab's selection and scroll position.*
  4. *Kept per catalogue, on this Mac: in the app's defaults, keyed by
     catalogue, so each catalogue returns to its own place and nothing is
     written into the catalogue.*
  5. *Saved as it changes, a moment after each change, so a crash or a
     forced quit comes back at nearly the same place.*

  When the remembered thing is gone (a deleted photo, an unmounted
  drive, a catalogue that cannot be opened): the nearest thing still
  there, without a message.
  Left to the build: a scroll position is remembered as the day or photo
  at the top, not as a distance, so it survives a resized window and a
  changed library.
  Done when quitting and starting again shows the same tab, the same
  place in it and the same open photo, on a trial catalogue, after a
  clean quit and after a forced one, and a missing photo or catalogue
  falls back quietly.
  *Built 2026-12-29, in the app only; no server change.
  `SessionState.swift` keeps one snapshot per catalogue in the app's
  defaults (`state.v1.<catalogue id>`), written half a second after a
  change and at quit. Nothing the views report before the restore is done
  replaces what was saved. A place in a list is a day or a group with its
  row as a hint: a day's row is found again by halving over one-day
  requests (`DayLocator`), a group's with `GetGroupIndex`. The window's
  frame is kept by the app itself, in the snapshot and under
  `state.v1.window` for the Mac (the window opens before the catalogue is
  known): the system's own frame saving kept the size but opened the
  window on the second display when it had been left on the first.*
  *Seen in the trial app on copies of the exports (94 files, 13 days),
  after ⌘Q and after `kill -9`: VU's scroll position, selected row and
  selected tile; the filters card open and a search run again with its
  counts and its place; BINNED's scroll position, selected group and
  candidate; a photograph open from VU under the search with its zoom,
  pan, selected recipe and the recipe's steps showing; one open from
  BINNED with zoom, pan and three tiles selected in the strip (the same
  picture to the pixel); Settings with two sections open; the window's
  place and size. With the remembered day and photograph made up (gone),
  the list and the viewer came up at the neighbouring day without a
  message. Ten unit tests (`SessionStateTests`).*
  *Not kept: which stacked groups are opened out on VU (a card's own
  state, lost on scrolling today as well); how far Settings and a day's
  reel are scrolled sideways or down; the strip's own scroll position in
  the viewer (it comes back centred on the open photograph); the panel's
  scroll position beyond bringing the selected step into view; full
  screen. Not seen: the PEOPLE tab coming back as the tab in front, a
  person filter, a second catalogue keeping its own state (unit test
  only), a selection in the strip made with ⌘-click (made with ⌘A).
  Unrelated and seen on main too: `StripFillWidthTests` fails in this
  session (rows 17 pt narrower than the list).*

- **FACE-FIX-1 — choosing a face for one person changes another person's
  face.** *Added 2026-12-27 (reported by the owner). A bug; needs
  investigation before a fix.* On the People tab, choosing the face that
  stands for a person sometimes changes the face shown for a different
  person. It does not happen every time, and the conditions are not
  known yet.
  To find out first: whether the wrong change is stored by the server
  or is only how the app draws the tab (does it survive a relaunch);
  whether the two people share something (a photo both appear in, a
  merge in their history, neighbouring places in the list); and whether
  the choice is sent by cluster id, by face id or by position in the
  list.
  Done when the cause is found and written here, the change is fixed,
  and a test chooses a face for one person and checks that every other
  person's face is unchanged.
  *Cause found and fixed 2026-12-30.* Stored by the server, not a
  drawing fault: the choice is sent by cluster id and face id, and the
  two people share nothing. The face scan loads a copy of every group at
  the start of a tick (every 15 s; a tick was seen to take 12 to 14 s)
  and, when a face joined a group or a group won an automatic merge,
  wrote the group's whole row back from that copy, cover and "chosen by
  the user" mark included. A cover chosen during the tick was written
  over and its mark cleared. The People tab reloads only after an
  action, so the loss showed when the next person's face was chosen.
  Now the scan writes the centroid and size, and the cover is decided in
  the same statement on the row as it is then (`FacesOps::joinCluster`,
  `absorbCluster`): a chosen cover is never replaced. Tests
  `FaceScanTest.APinMadeDuringATickSurvivesAJoin` (also checks another
  group's cover is unchanged) and `...SurvivesAMerge`; the first failed
  before the fix. Not seen in the app. Left as it is: a group's size and
  centroid changed by the user during a tick ("not this person") can
  still be written over from the copy until the next recompute.

- **TIP-1 — the app shows what a control does.** *Added 2026-12-27
  (from API-FIX-1).* The server now sends a sentence for every tool and
  every parameter (`ToolDescriptor.description`,
  `ParamSpec.description`: what it does, its unit, which way it goes),
  and the same for masks. The app receives them and shows none.
  To build: hovering a slider, switch or picker in the adjustments
  panel shows its sentence in the app's callout; hovering a tool's row,
  and a tool in the "add" list, shows the tool's sentence. A recipe's
  knob shows the knob's own description from the recipe when it has
  one. No new server work; nothing shown when a description is empty.
  Done when every control of every tool shows its sentence in the trial
  app, and the callout does not get in the way of dragging.
  *Built 2026-12-28. Every control a tool or a mask draws from its
  descriptor (slider, switch, picker, curve) shows its description in
  the app's callout after the pointer has rested on it for 0.6 s; a
  press, a right click or the wheel takes any text callout down, so it
  is gone while a slider is dragged. A tool's name in its chain row and
  a tool in the Catalogue show the tool's. The descriptions were written
  for an agent as much as for a person and run long, so the app shows
  the first sentence of a tool's and the first two of a parameter's. A
  recipe parameter shows its own description, in the callout now, not
  the system tooltip. Seen in the trial app: the Temperature slider,
  the callout gone during a drag, a chain row, a Catalogue chip. Not
  gone through tool by tool; a lane's Feather and Strength and the
  "Only if" sliders have no description from the server and show none.*

- **PIPE-OPT-1 — a faster processing pipeline.** *Planned 2026-12-26;
  merged to main. Steps 1 to 6 are built; what each leaves open is said
  under it. Step 7 (GPU) waits for the owner. Open after 2026-12-28:
  rendering only the visible region when zoomed in (step 6), which needs
  its own design.*

  **Measured (M4 Pro, preview long side 2560, four photos from the
  exports folder, median of nine slider ticks).** Before: a six-step
  colour chain ticks in 15 ms dragging its last step and 33 ms dragging
  its first; clarity + sharpen 21 ms; a three-lane split 115 ms and a
  split inside a lane 110 ms, whichever lane step is dragged. In the
  split, recomputing the lanes' masks was 46% of the tick and re-running
  the untouched lanes most of the rest. After step 2: the three-lane
  split 45 ms, the nested one 37 ms; plain chains unchanged. What is
  left in a tick, in order: the JPEG encode (8 to 11 ms, every tick,
  half the time of a short chain: step 4), the merges of every lane
  (about 12 ms: they still all run, since each sees the one before),
  then the tools themselves (step 3). A first denoise is about 1.1 s
  and is cached afterwards. Run it with
  `./bin/all_unit_tests --gtest_also_run_disabled_tests
  --gtest_filter='PipelineBench.*'`; `VURIO_BENCH_DIR` adds real photos.

  **How it works today.** In the live preview the server keeps the
  picture as it stood after each trunk step, per photo, at the preview
  size, and a change resumes from the nearest saved step before it
  (`PreviewSession::render`, keyed by each node's prefix hash). So only
  the steps from the changed one onward re-run. A split with all its
  lanes is one step: changing one tool in one lane re-renders every lane
  of that split and any split nested in it. Every preview ends with a
  fit, a JPEG encode and a send. Full-size renders, exports and
  thumbnails run the whole chain from the start each time; only the
  finished full-size picture is kept, per revision. The tools are OpenCV
  on float pixels on the CPU, with no GPU path.

  **What the measurements are for.** They are developer instrumentation,
  not a per-photo feature: a timer around each stage of a render, read
  over a few representative chains and photos. They pick which step
  below to build first, set a target (a slider feels live at about 30 ms
  a tick and is usable to about 100 ms), prove a change worked on the
  same chains before and after, guard against later regressions, and
  say whether the GPU work is needed at all. They also answer EXPORT-2
  (is export time render, AI finishing or file writing).

  **Hardware.** Absolute times differ per machine; which stages dominate
  mostly does not, and each before/after comparison is run on one
  machine. Targets are checked on the floor machines (an M3, an RTX 4070
  class PC). The benchmark ships as a command that runs on built-in
  synthetic pictures and chains, so anyone can produce the table on
  their own hardware.

  **Measuring and adapting share the timers.** The same per-stage timers
  serve two readers: we read them to decide what to optimise, and the
  app reads them while running to keep a drag responsive on any machine
  (step 6). Adapting at run time needs no per-machine setup, but it only
  chooses among what exists and trades sharpness for speed, so it does
  not replace steps 2 to 5; it needs smoothing so the size does not
  flicker between ticks.

  1. **Measure.** *Built: `RenderTimings` on every preview result
     (`PreviewResult.timings`) and the `PipelineBench` report. Built
     2026-12-27 (#105): an export times decode, each node, fit, denoise,
     upscale, metadata, encode and write (`ExportResult.timings`) and
     logs them in one line; a preview logs its stages at debug level;
     the stages travel to the app in `PreviewFrame.stages`
     (`PreviewRenderer.lastStages`). Not done: the app shows them
     nowhere; no baseline table of exports.*
     Per-stage timers in the preview and export paths
     (base load and scale, cache lookup, each node, each lane's steps,
     mask and merge, fit, encode), returned with a preview and logged;
     a benchmark command over synthetic pictures and chains; a baseline
     table on this Mac from copies of real photos.
  2. **Cache inside splits.** *Built for the live preview: a lane's
     coverage and its rendered steps are kept in the session's cache
     (`LaneCache`), the pictures as half floats so a three-lane split
     fits the default 384 MB. A geometric mask (linear, radial, brush)
     inside a lane that is re-rendered is still recomputed, though it
     does not depend on the pixels.* Keep each lane's rendered result and its
     mask coverage, keyed by the lane's own content and the split's
     input, so a change in one lane redoes that lane and the merges
     after it. Nested splits get the same treatment.
  3. **Fuse colour-only steps.** A run of consecutive per-pixel tools
     (exposure, contrast, saturation, curves, grade and the like)
     becomes one pass, or one 3D lookup table, instead of a pass over
     the picture each. Needs each tool to declare itself point-wise.
     *Built 2026-12-26, not yet run in the app.* Twelve tools declare
     `pointwise` (exposure, brightness/contrast, white balance,
     saturation, hue, monochrome, colour filter, gamma, levels, curves,
     channel mixer, colour grade; not the colour mixer, which smooths
     its maps, nor vignette or grain, which depend on position). A row
     of them runs as one pass: the picture goes through the whole row
     half a megabyte of rows at a time, strips in parallel
     (`RenderPlan::applyPointwiseRun`). Same arithmetic, so the same
     picture as node by node (a test holds it to 1e-5), in previews,
     exports and full-size renders alike; no lookup table, so no
     interpolation error. Only the run's result is cached, and a run
     stops in front of the node being changed so later ticks resume
     right before it. Measured on an M4 Pro while the machine was busy,
     fused against node by node, back to back: six colour steps,
     dragging the first, 26 to 31 ms a tick becomes 11 ms at 2560 (6.5
     to 7 ms becomes 3 ms at 1280); dragging the last is unchanged. The
     gain is fewer stores and cache locality: OpenCV already ran each
     tool on every core. Open: a true single pass (composing the
     matrices and per-channel curves into one transform) would go
     further but changes the arithmetic; a run inside a lane does not
     stop in front of its changed node.
  4. **A cheaper round trip.** The JPEG encode on the server and decode
     in the app on every tick is fixed overhead: a faster encoding for
     the local case, or shared memory.
     *Built 2026-12-26, not yet run in the app.* A client on the
     server's machine sets `accept_shared_frame`; the server then leaves
     the frame as 8-bit BGRX pixels in a POSIX shared memory object
     (`SharedFrames`, `PreviewFrame.shared`) and the app maps it and
     draws from it: no JPEG is encoded, sent or decoded. The app
     unlinks the name on taking it; the server unlinks any frame not
     collected within four newer ones, and all of them on exit. A server
     elsewhere, or a frame that could not be taken, falls back to the
     JPEG (and stays there for the session); `VURIO_PREVIEW_JPEG=1`
     forces it. Measured on an M4 Pro, per tick: server encode 8 to
     12 ms at 2560 (2 ms at 1280) becomes pack + share 2.3 ms (0.6 ms);
     app decode 16 ms at 2560 (7.5 ms at 1280) becomes about 1 ms. A
     short colour chain at 2560: 14 ms to 7 ms on the server. The frame
     is also free of JPEG loss. Still JPEG: lane thumbnails, and a
     remote client. Open: a frame is copied twice on the server (float
     to 8-bit, then into the shared object); converting straight into
     the mapping would save about 1 ms at 2560.
  5. **A lighter cache.** *Built 2026-12-27 (#105): the last node's
     picture is kept without a copy and a fully cached chain is read
     without one (0.8 ms less a tick at 2560). Tried and dropped: half
     floats for node outputs. Converting costs more than copying (store
     0.8 ms became 1.9 ms, resume 0.8 ms became 1.6 ms), so they would
     only buy memory, which is not what limits a tick. Not done: saving
     every few steps.*
     *Built 2026-12-28: the cache keeps what the next change will read.
     Found on a 26 MP RAW with a nine-step chain: the frame after every
     drag started from the first node (`resume@0/9`), because each tick
     of the drag stored the pictures of the dragged node and every node
     after it, which nothing reads again, and plain LRU threw out the
     rest size's pictures in front of the dragged node to make room. Now
     (1) from the node being changed onward only the finished picture is
     kept (no copy), marked as passing, and a passing picture is dropped
     once two renders of its view have gone by without reading it, so
     before/after and the same plan again still read it; a split under
     the changed node keeps its lanes the same way; (2) when room is
     needed, a picture of an earlier state of the chain goes before any
     picture of the current one; (3) a session's first chain counts as
     nothing changing. Measured on the trial server, same photo and
     chain, 30 ticks of the white balance at 1280 then the rest frame at
     2560: 312 ms from the first node before, 221 ms resuming at node 5
     after (node 6 on the next release); a tick's store stage went from
     0.7 ms to 0. Dragging a tool in a nested lane: 14 ms a tick. Test
     `PreviewSessionTest.TheFrameAfterADragResumesInFrontOfTheChangedNode`.
     Left: the rest frame still runs everything from the dragged node
     on at 2560 (here the colour mixer and the split, about 200 ms).* Each saved step is a full float picture (about
     50 MB at preview size), copied in and out. Half-float storage, or
     saving every few steps, cuts memory traffic.
  6. **Render only what is seen.** *Built 2026-12-27 (#105); in the
     trial app the picture followed a slow drag and was sharp at rest,
     but the size changing rungs was not observed: while a control is dragged the app asks for a
     frame on the ladder 640, 960, 1280, 1920, 2560, starting at 1280;
     it steps down when round trips average over 40 ms and up when under
     14 ms, after four frames at a size (`PreviewSizer`). At rest it
     asks for 2560 as before. Not done: rendering only the visible
     region when zoomed in.*
     *2026-12-28: the size stepping along its ladder was seen, in a
     trace of the trial app's frames while the white balance of a 26 MP
     RAW was dragged: 2560 at rest, 1280 as the drag began, then 960 and
     640. The visible region was looked at and not built, because it is
     not an optimisation of what exists but a new contract for every
     tool: a tool is handed a whole picture and nothing says where a
     piece of one lies in it, so vignette and grain (position), dehaze
     and auto levels (statistics of the whole picture), local tone,
     clarity and the blurs (a neighbourhood that needs a margin),
     detected masks and every geometry node would each need to be told
     the full canvas and the piece's place in it, and a session would
     need the photograph at full size, not at 2560. To design before
     building: the region contract (canvas size and offset in the render
     context, a margin each tool declares, tools that must see the whole
     picture and so switch region rendering off for a chain), and where
     the full-size base comes from (the full-size store already keeps
     the developed original).* While dragging, render smaller and
     refine on release, with the size adapted from the measured tick
     time; when zoomed in, render the visible region.
  7. **GPU.** Per-pixel tools and blurs on Metal, with an equivalent
     elsewhere. The largest gain and the largest job; done last, and
     only if the numbers after steps 2 to 6 still call for it. A
     discrete card pays to copy pixels to and from it, so this needs
     numbers from both floor machines.
- **PIPE-FIX-1 — a split inside a lane works on its parent lane only.**
  *Added 2026-12-26; a bug fix and an optimisation of the processing
  pipeline, not a feature. Built 2026-12-27 on `pipe-fix-nested-lanes`
  (#103) and checked in the trial app the same day (picture, solo,
  overlay and thumbnail of a gradient lane inside a sky lane).*
  - *Found:* the final picture and the overlay tint were already held
    to the parent lane. Solo of an inner lane showed the untouched
    picture outside the parent instead of grey, and the inner lane's
    thumbnail left everything outside the parent bright, as if the lane
    reached there. Both are fixed: a lane's steps are rendered knowing
    the product of the enclosing lanes' coverages
    (`RenderOptions::parent_coverage`).
  - *Optimisation, built:* a lane that reaches nothing is skipped; a
    lane is merged only inside the box its effective coverage occupies,
    and rendered only there when its steps are all point-wise. Three
    small lanes at 2560: 18.6 ms a tick becomes 9.7 ms; other chains
    unchanged. A lane with a split inside keeps its picture under its
    parents' masks as well as its steps.
  - *Open:* the box is found again on every tick (0.6 ms a lane at
    2560; it could be kept with the mask); a lane with a spatial step
    or a split inside still renders the whole frame; a detected inner
    mask is still computed for the whole picture.

  *The entry as written:* A lane of a split inside a lane reaches no
  further than the lane that holds it. With a sky lane split again by a
  linear gradient and Levels in the gradient's lane, Levels changes the
  part of the gradient that lies on the sky and nothing else in the
  picture. The inner lane's effective coverage is its own mask times
  every enclosing lane's mask (and strength), at any depth.
  - *What the code does today (read, not reproduced):* `applySplit`
    merges the inner lanes into the outer lane's picture with the inner
    masks alone, and the outer lane is then merged into the trunk with
    its own mask, so the final picture should already be confined to the
    sky. No test holds that, and the user reports seeing the rest of the
    picture change. First job: reproduce it in the app (sky lane, linear
    gradient split inside, Levels) and find where it leaks: the render,
    the document the app saves for a nested split, or a view (solo,
    overlay, lane thumbnail, mask handles) that shows the inner mask
    without the parent's.
  - *Fix and tests:* a render test that a nested lane changes no pixel
    outside its parent's coverage, at two and three levels, for the
    final picture and for solo, overlay and the lane thumbnail; overlay
    and thumbnail to show the effective coverage (inner times parents).
  - *Optimisation:* pass the parent's coverage down, so an inner lane is
    rendered and merged only inside the bounding box of the effective
    coverage, and skipped where that is empty; a detected inner mask is
    then computed for that region only. Belongs with PIPE-OPT-1 steps 2
    and 6.

- **PIPE-COMPILE-1 — a chain is compiled before it is rendered, in linear light.**
  *Specified 2026-12-26 with the owner; built 2026-12-27, §11 steps 1 to
  8, pull request #109. The entry stays as the specification (the
  published one is `spec/pipeline/v1/rendering.md`). Where it says "the
  agent decides", the choice and its reason are in the pull request and
  summarised here.*

  **Built and measured (2026-12-27).**
  - *What runs.* A chain is lowered to ops, merged, grouped by domain and
    planned once into a program; a render logs what it was compiled to
    (`run[M A M C] sharpen split{run[C] | kept}`) at debug level and the
    benchmark prints it. Working space `linear-srgb`, engine epoch 2, both
    in `DescribeTools`. One clip, at the end. 77 render vectors
    (`render_conformance.json`) hold every colour tool and blend to
    1/1024, merged and unmerged.
  - *Speed, 2560 on the M4 Pro, frames as the app gets them, tick before →
    now:* six colour steps, first dragged 7.4 → 4.6 ms (§12 asks 6); last
    dragged 7.1 → 5.8; detail 9.6 → 8.6; denoise 3.6 → 3.8; three lanes
    26.1 → 25.9; nested lanes 18.6 → 16.5; small lanes 8.8 → 8.6. The
    same on the exports photographs. The pack to 8 bits, E included:
    about 1 ms. Compiling 30 nodes, tables included: 0.21 ms.
  - *Look.* The four packaged recipes over 119 copies of the exports
    photographs against the old engine: 0.2 to 1.0 levels of 255 on
    average, 3.6 at worst (§8 asks 4); the finite guard changed no value.
    An export and the preview of the same edit at the same size agree to
    one level.
  - *The agent decided.* E and L are tables read with interpolation (8193
    samples; E over the root of the value so its steep start is evenly
    sampled), exact outside them, worked out four values at a time on
    Apple silicon: accurate to 1e-5 and several times faster than `pow`.
    A fourth pass beyond §5's three: between two matrices, "to encoded,
    the affines and curves, back to linear" is tabulated once a channel
    and read once a value (a gain a channel joins it); it can be turned
    off in tests like the others, and gives the same picture within 1e-4.
    A row of geometry steps is one resampling, Lanczos-4 (area when
    shrinking past a half). A split whose lanes are all colour steps is
    run strip by strip without a full-size copy per lane.
  - *Found in the trial and fixed.* An export with lanes and a size limit
    failed: the limit travelled into a lane's own render.
  - *Not done.* `rendering.md` gives formulas for the colour tools and
    blends, not yet for the spatial tools (sharpen, clarity, blur, grain,
    vignette, denoise). Nothing in the app shows what a chain was compiled
    to (log and benchmark only). Seen and left: a RAW file's export under
    a size limit came out one pixel shorter than its preview (1280×853
    against 1280×854): the two round from different base sizes.

  **Decided by the owner (2026-12-26).**
  1. *The look may change.* The software is unreleased and under
     development: saved edits, packaged recipes and exports may look
     different after this work. Nothing has to match today's output.
  2. *Clipping happens once, at the end.* Values may leave 0..1 between
     steps; a later step can bring back what an earlier one pushed out.
     A tool that needs 0..1 clips its own input and says so (§4).
  3. *The working space is linear light,* now, for every photo (not
     per source kind).
  4. *One compiled chain for everything:* live preview, full size,
     thumbnails and export run the same compiled form with exact maths:
     merged matrices and merged per-channel curves. No 3D colour lookup
     grid anywhere in the engine. (The `.cube` LUT *tool* of CATCHUP-7
     is a tool a user adds, not this.)

  **Why.** Today the document is compiled into a render plan that is
  then interpreted tool by tool (PIPE-OPT-1 step 3 only groups the
  point-wise tools into a strip pass; every tool still touches every
  pixel and clips). Compiling rewrites the plan into fewer, cheaper
  operations, and gives one place that defines what a chain *means*,
  which the published pipeline specification lacks (SPEC-1 defines the
  file, not the pixels).

  **§1 What "compiled" means.** Four stages, each a function of the one
  before; (a) and (b) exist today.
  - (a) *Document* → (b) *resolved plan*: conditions evaluated, knobs
    and drivers turned into numbers, identity and disabled steps
    dropped (`AdjustmentDocument::compile`, unchanged in role).
  - (c) *Lowered plan*: every point-wise node is replaced by the short
    list of primitive operations (§3) it stands for. A tool lowers
    itself: `virtual bool lower(const ToolState&, OpList&) const`; a
    tool that returns false is run by its `apply` as today. Spatial
    tools, geometry and splits stay nodes.
  - (d) *Optimised plan*: the passes of §5 merge and drop operations.
    The result is a list of *segments*: `Run{ops}` (point-wise, one
    strip pass), `Spatial{node}`, `Geometry{nodes}`, `Split{lanes}`
    (each lane's steps compiled the same way, recursively).
  Compiling is done per render and is cheap: under 0.3 ms for a
  30-node chain on the M4 Pro (a test measures it); it is not cached
  beyond what stage (b) already is.

  **§2 Pixel values.**
  - *Working space:* linear light with the sRGB (Rec.709) primaries and
    white point, 32-bit float, BGR channel order as today, unbounded.
    Named `linear-srgb`. The name is recorded by `DescribeTools`
    (`working_space`) and in `rendering.md` (§9), so a wider space
    (CATCHUP-6, owner) is later a contained change.
  - *Encoded values* are what a JPEG stores. `E(x)` is the sRGB
    transfer function (the piecewise one, 12.92 / 1.055·x^(1/2.4) −
    0.055) and `L(v)` its inverse, both extended to all reals as odd
    functions: `E(−x) = −E(x)`. So an affine change on encoded values
    stays invertible below black and above white.
  - *In:* a decoded picture (8 or 16 bit) is divided by its maximum and
    passed through `L`. The source's ICC profile is ignored as today
    (CATCHUP-6). Whatever the RAW developer hands over is treated as
    encoded sRGB as today; a linear hand-over from RAW is RAW-LOOK, not
    this entry.
  - *Out:* at the end of the chain only: clip linear to 0..1, apply
    `E`, quantise (round to nearest; no dither). This is the one clip.
  - *Accuracy of `E` and `L` in the engine:* within 1e-5 in encoded
    units over −0.5..4 linear; how (tables, polynomial, SIMD) the agent
    decides. The 8-bit pack of a preview frame, `E` included, stays
    under 2.5 ms at 2560 on the M4 Pro.
  - *Finite guard:* at the end of every `Run` and after every
    `Spatial` node, a value that is not finite becomes 0 and values are
    held to −16..+64 linear. A guard against runaway numbers, not part
    of any look; a test shows it never triggers on the exports set with
    the packaged recipes.
  - *A frame knows its domain.* `Frame` gains `domain` (`Linear` or
    `Encoded`). A node declares the domain it works in
    (`ToolDescriptor::domain`); the engine converts only when the next
    segment needs the other one, so neighbours in the same domain share
    one conversion. Cached frames keep their tag. Everything that
    leaves the engine or is compared across nodes (cache hits, lane
    merges, the final output) is defined in `Linear`.

  **§3 Primitive operations** (an `Op`; all per pixel, position-free).
  | Op | Meaning | Domain |
  |---|---|---|
  | `Matrix` | `out = M·in + o`, M 3×3, o a 3-vector, double precision when compiled | linear |
  | `EncAffine` | per channel `E(out) = a·E(in) + b` | encoded |
  | `EncCurve` | per channel `E(out) = f_c(clip01(E(in)))`, `f_c` a table of 4097 samples over 0..1 read with linear interpolation | encoded |
  | `Kernel` | a named per-pixel function with a small fixed parameter block, for what is not separable (`grade`, a non-normal blend). Never merged, runs in the strip pass | declared by the kernel |
  A `Run` is executed strip by strip on all cores
  (`applyPointwiseRun`, kept), each strip going through the run's ops
  while in cache. An op is one vectorised loop over the strip.

  **§4 The tools.** Formulas are normative; ranges and defaults are
  retuned by the agent (§8) and listed in the pull request. `Y` is
  linear luminance, 0.2126 R + 0.7152 G + 0.0722 B.
  | Tool | Lowers to | Definition |
  |---|---|---|
  | `exposure` | `Matrix` | every channel × 2^ev: true photographic stops |
  | `white_balance` | `Matrix` | diagonal gains from temperature and tint as today, on linear values, scaled so `Y` of a neutral is kept |
  | `saturation` | `Matrix` | `Y + s·(in − Y)` |
  | `hue` | `Matrix` | today's YIQ rotation, applied to linear values |
  | `monochrome` | `Matrix` | weights (preset or custom, normalised) to grey, then the tint row scale, as today |
  | `color_filter` | `Matrix` | today's diagonal gain |
  | `channel_mixer` | `Matrix` | the 3×3 as entered |
  | `bright_contrast` | `EncAffine` | `a = 1 + contrast`, `b = 0.5 − 0.5·a + brightness`: pivot at encoded mid-grey |
  | `gamma` | `EncCurve` | `v^(1/γ)`; clips its input |
  | `levels` | `EncCurve` | today's map; clips its input |
  | `curves` | `EncCurve` | channel(master(v)); clips its input |
  | `color_grade` | `Kernel grade` | today's maths on encoded values, weights from encoded luma clipped to 0..1 |
  | `vignette` | not lowered (position) | a multiply on linear values: light falloff |
  | `blur` | spatial | linear |
  | `sharpen`, `clarity`, `dehaze`, `denoise`, `grain`, `luma_key`, `hsl` | spatial | encoded; `hsl` clips its input (HSV needs 0..1) |
  | NAFNet, Real-ESRGAN (export finishing) | spatial | encoded, input clipped: trained on encoded pictures |
  | `rotate`, `crop`, `perspective`, the fit to size | geometry | resampling on linear values |
  A node's own *strength* and *blend*: with blend `normal`, the mix
  `in + s·(f(in) − in)` is taken in the op's domain and folds into the
  op (`Matrix`: `(1−s)·I + s·M`; `EncAffine` and `EncCurve` likewise),
  so the node stays one mergeable op. Any other blend makes the node a
  `Kernel`.
  *Blend modes:* `normal` as above; `linear_add` adds linear values;
  every other mode (`multiply`, `screen`, `overlay`, `soft_light`,
  `hard_light`, `darken`, `lighten`, `difference`, `exclusion`,
  `color_burn`, `color_dodge`, `hue`, `saturation`, `color`,
  `luminosity`, `add`) is computed on encoded values clipped to 0..1,
  as today, because their definitions assume a perceptual scale.
  *Masks:* `luminance` and `color_range` read encoded values (their
  parameters keep their meaning); geometric and detected masks do not
  read pixels. A lane is merged into the trunk on linear values:
  `trunk + coverage·strength·(lane − trunk)`.
  *What reads the source and so does not change:* scene signals,
  condition inputs, histogram facts, detectors, duplicate analysis.
  They keep reading the encoded source pixels; the condition
  conformance vectors stay untouched.
  *View aids* (solo's grey, the overlay tint, the thumbnail's dimming)
  are defined on encoded values: grey is encoded 0.5.
  *Pick* (`AdjustmentTool::pick`) still receives an encoded colour; a
  tool that solves for parameters (white balance) solves them for the
  linear maths.

  **§5 Optimisation passes,** in this order, each with its own unit
  test of "same picture with the pass on and off" (max difference
  1e-4 encoded):
  1. *Identity removal:* an op that changes nothing within 1e-9 is
     dropped (replaces today's per-tool "is at defaults" where it can).
  2. *Merge neighbours:* `Matrix∘Matrix → Matrix`;
     `EncAffine∘EncAffine → EncAffine`; `EncCurve∘EncCurve`,
     `EncAffine∘EncCurve` and `EncCurve∘EncAffine → EncCurve`
     (resampled at 4097 points; an `EncAffine` merged into a curve
     takes the curve's input clip, which is the documented behaviour of
     the pair). Repeated until nothing merges.
  3. *Domain grouping:* conversions are placed so each maximal group of
     encoded ops has one `E` before and one `L` after; a run that ends
     where the next segment wants encoded values leaves them encoded.
  4. *Masked lanes* (§7). 5. *Geometry merge* (§7).
  No pass reorders operations that do not commute. Not in scope:
  commuting a diagonal matrix past a power curve, dead-step
  elimination, any approximation.
  *Dragging:* as today, a run is cut in front of the node being
  changed (`fuse_break_before`), so the part before it is compiled and
  cached once and each tick compiles and runs only the rest. The same
  cut now applies inside the lane being changed.

  **§6 Caches and keys.**
  - A segment's key is a hash of what it does, not of how the document
    spells it: for a `Run`, the bytes of its ops after §5 (doubles
    rounded to 12 significant digits); for other segments, as today.
    The prefix hash chains segment keys. (This ends the "0.0 against 0"
    and partly-filled-params pitfalls recorded under FULLRES-1.)
  - `kEngineEpoch` (new, starts at 2) is part of every render key: the
    preview cache, the full-size store, lane thumbnails, the revision
    hash of a saved edit. Raising it makes every stored render stale;
    it is raised by this work once and by any later change of §2 to §4.
  - The preview keeps frames as today; lane pictures stay half floats
    (linear values in half precision are finer than 8 bits everywhere
    above encoded 0.002; a test holds cached against fresh to mean
    0.05, max 8 of an 8-bit level, as now).

  **§7 Larger rewrites** (after §1 to §6 work and are measured).
  - *Masked lanes.* A lane whose steps compile to one `Run` is rendered
    without a fork copy or a lane picture: per strip,
    `out = in + coverage·strength·(run(in) − in)`. Lanes of a split
    that all qualify run in one pass over the strip, in order. Needs
    PIPE-FIX-1's effective coverage (inner × parents) first.
  - *Geometry merge.* Consecutive geometry nodes, and the fit that
    follows the chain, compose into one transform and one resampling
    (sharper and cheaper than one resampling each); a crop alone stays
    a view. Resampling filter: area when shrinking by more than 2,
    else Lanczos-4; on linear values.

  **§8 What has to be retuned** (the look may change, the tools must
  still be usable): slider ranges and defaults of the re-defined tools
  (exposure in true stops wants a wider range; the agent decides);
  `auto_enhance.cpp` (AUTO-1), which solves for tool parameters; the
  white-balance pick; the four packaged recipes in `assets/recipes` and
  the examples under `spec/pipeline/v1/examples`. Recipes are refitted
  so that, over the exports photographs, the mean absolute difference
  to their render before this work is at most 4 of an 8-bit level; a
  recipe that cannot get there is listed in the pull request with
  before and after pictures. Parameter versions are *not* raised and
  `kMinor` stays 0: SPEC-3's rules 3 and 4 bind from the first release,
  and this is the owner's stated exception before it.

  **§9 The published specification.**
  - `spec/pipeline/v1/rendering.md`: §2 to §4 of this entry as the
    normative text of what a pipeline does to pixels (transfer
    functions, the order of operations, domains, each tool's formula,
    blends, masks, the single clip).
  - `spec/pipeline/v1/render_conformance.json`: render vectors. Each
    holds a 16×16 linear float picture (inline, including values below
    0 and above 1), a pipeline, and the expected encoded output. An
    engine conforms when every value is within **1/1024** (encoded).
    At least: one vector per tool at two settings, one per blend mode,
    strength below 1, a two-level split with luminance and linear
    masks, a chain that leaves 0..1 and returns, a chain that clips at
    the end. Written by a unit test with `VURIO_UPDATE_SPEC=1` and
    checked by it otherwise, as `api.lock.json` is; from the first
    release on an existing vector is never edited (SPEC-3 rule 5).
  - `DescribeTools` adds `working_space` and `engine_epoch`.
  - This settles the open question of how strict conformance is: a
    tolerance, not bit equality, so another engine (GPU, another
    platform) may compile differently.

  **§10 Seeing what was compiled.** `RenderTimings` carries the
  compiled plan as one line (`run[M C] sharpen run[M] split{run[C]}`);
  the benchmark prints it and the server logs it at debug level.
  `RenderOptions::optimise = false` runs the lowered plan unmerged
  (the tests' reference); there is no switch back to the old maths.

  **§11 Order of work,** one commit or more per step, tests with each.
  1. `Frame::domain`, `E`/`L`, linear in and out, `kEngineEpoch`;
     every tool declared `Encoded` and bracketed. *The picture must
     not change yet:* renders of the exports set match the build
     before within 1 of an 8-bit level.
  2. The single clip: per-tool clips removed, input clips where §4
     says so, the finite guard.
  3. `Op`, `lower`, the executor, the twelve point-wise tools in their
     §4 definitions; passes 1 to 3; keys from ops.
  4. Spatial tools, geometry, blends, masks and lane merges in their
     §4 domains.
  5. Retuning (§8).
  6. Masked lanes, then geometry merge (§7).
  7. `rendering.md`, the render vectors, `DescribeTools`.
  8. Measure (PipelineBench on the exports set, quiet machine, against
     the numbers under PIPE-OPT-1) and check in the trial app: each
     packaged recipe on ten photographs and five RAW files from
     `exports/raw`, a three-lane split, an export, with screenshots.

  **§12 Done when.** Every unit test passes, the render vectors
  included; merged against unmerged within 1e-4; six colour steps
  dragged at the first step tick in 6 ms or less at 2560 on the M4 Pro
  (11 ms fused today, 24 before) and no benchmark chain is more than
  10% slower than before this work; an export and the preview of the
  same edit differ by at most 1 of an 8-bit level at the same size.

  **§13 Not here.** A GPU executor (PIPE-OPT-1 step 7, owner: the op
  list of §3 is what a shader would be generated from); a wider or
  per-photo working space, ICC (CATCHUP-6); HDR output; a linear
  hand-over from RAW (RAW-LOOK); re-deriving the encoded-domain
  spatial tools for linear light; highlight recovery in tools that
  clip their input (`curves`, `levels`, `hsl`). Not checked by the
  run: the second floor machine (RTX 4070 class).

- **AUDIT-1 — audit trail.** *First part built 2026-12-26; run in the
  trial app 2026-12-27 (an eject and a restore from VU, the viewer and a
  fold tile each leave their row). The rest built 2026-12-27 (#114), but
  the actor's identity; run in the trial app 2026-12-27 (the five rows of
  an eject, a restore, a rotation, its undo and an export; the filter; a
  catalogue created, renamed and deleted; "Show older" from 100 to all
  125 rows; a narrow window). Seen there and left: a catalogue deleted
  while open leaves no row for the switch back to the default; the
  errored and ignored ejects, a location moved and a missing file located
  were not run in the app. Seen and not part of the trail: a catalogue
  renamed while open lists its own import folder a second time under the
  old path in Settings › Catalogues (CAT-3's rename; also on main).* A table `audit_events` (event, file, path before, a JSON
  detail, who asked, when) that is only ever added to; `AuditOps` writes
  it. There are two trails. The catalogue's own, in its database:
  `eject` and `restore` (with `detail.category` for the errored and
  ignored ejects), `purge`, `export`, `edit` (a step, undo and redo, a
  snapshot, an applied recipe, Auto; a commit that stores nothing leaves
  no row), `edits.root`, `catalogue.add` (a drop, imported or linked),
  `location.add`, `.remove`, `.move`, `file.relink`, `recipe.save`,
  `.update`, `.archive`, `.delete`, `.import`. The app's, in the app
  database, so that it outlives a catalogue: `catalogue.create`, `.open`
  (a switch), `.default`, `.rename`, `.move`, `.delete`, `.locate`; a
  change to the open catalogue is recorded when it is done after the
  restart and still names who asked. The names are in
  `include/database/audit_ops.hpp`; a request handler opens an
  `Audit::ActorScope` and everything recorded on its thread carries that
  actor. `AdvancedSettingsService.ListAuditEvents` reads either trail,
  newest first, a page at a time, filtered by kind; Settings › Audit
  Trail lists it (the words are made in the app, `AuditSection.swift`).
  The actor is the client's address as the server sees it; over the
  app's local socket that is a run of escaped zero bytes, which the list
  shows as "this Mac". Still to do: a real device or user identity for
  the actor (owner). Not recorded, by the agent's reading of "what was
  done to the library": settings (export, eject fold, theme,
  configuration), people and face groups, resets and cache clearing,
  pausing, a fold or unfold (moves no file), and what the server does on
  its own (scans, sidecars it imports). An edit row is written for every
  commit of a chain, so a long editing session adds many rows; nothing
  trims the trail.
- **EJECT-FOLD-1 — old ejects fold into one tile a day.** *Built
  2026-12-26; run in the trial app 2026-12-27 (the tile and its click, the
  viewer's restore button, the delay in Settings both ways, nothing folded
  during a search). Seen there and left as it is: a day card's header time
  changes when its first photo is folded away.* A photo ejected longer ago than
  the delay (Settings › Ejected Photos, a day by default, kept in the
  catalogue) is not shown on its own: VU shows one tile at the tail of
  the day's reel with the count, which restores them all, and the viewer
  leaves them out of its strip and shows a restore button with the count
  for the day of the photo in view. Nothing folds while a search is
  active. BINNED is unchanged.
- **SEARCH-1 — improve AI search and search in general.**
  *Asked for 2026-12-25. Not scoped or designed, nothing built: what is
  wrong with search today, and what "better" means, is still to be said
  by the owner. Seen in the trial app 2026-12-27 on 58 real photographs:
  "people outdoors", "a boat on the sea" and "trees" found nothing, while
  "baby" gave 20 and "forest" 22 results that included black frames, and
  the server log shows the query structurer's answer refused often.*
- **HEAL-1 — a generative spot healing tool.**
  *Asked for 2026-12-25. Not scoped or designed, nothing built: the
  model, how a spot is marked in the viewer, and how the result sits in
  a photo's chain are all still to be decided. CAP-1d already lists
  "Retouch: inpaint or heal" as a lower-priority tool; this is that item
  asked for by name, with a generative model.*
- **RECIPE-AI-1 — generative AI assisted recipe generation.**
  *Asked for 2026-12-25. Not scoped or designed, nothing built: the
  model (local or online), what the user gives it (a description, a
  reference picture, the photo itself), and how a generated recipe is
  checked and offered are all still to be decided. A recipe is a
  pipeline file with a published schema (SPEC-1), so a generated one
  can be validated before it is shown.*
- **EXPORT-2 — optimize export.**
  *Asked for 2026-12-25. Not scoped or measured, nothing built: what to
  optimize (time per photo, a whole day's export, memory, file size) is
  still to be said by the owner. Known today: EXPORT-1 exports one photo
  at a time, and AI denoise and upscale take about a minute per photo
  each.*
- **EXPORT-1 — export from everywhere, in one click, with settings behind
  a gear.**
  *Asked for 2026-12-24, implemented 2026-12-24 on branch `export_control`,
  uncommitted when written. No spec document; the design is the header of
  `swift_ui/Sources/swift_ui/Adjustments/ExportSheet.swift` and of
  `include/adjustments/export_renderer.hpp`. Tried in an isolated trial
  instance on generated photos (day reel, viewer, search row, HEIC,
  source-file copy, missing folder), and on 2026-12-27 in the trial app on
  copies of real photographs and RAW files (⇧⌘E, a whole day, search
  results, the "(2)" name, the two switches, a source-file copy compared
  byte for byte, cancel, the progress line, the settings carry-over). Not
  tried by the owner.*
  - *Where: the viewer's control bar (also ⇧⌘E and the chain menu), each
    day card's header (the whole day as the view shows it, pages not yet
    loaded included), and the search row (every photo the search or the
    person filter found). The old export sheet is gone.*
  - *The button is Apple's send icon. One click exports at once with the
    saved settings (decided 2026-12-24). More than 20 photos in one click
    asks first. Exports run one after another in one queue
    (`ExportCenter`); the button shows the progress, the settings panel
    has Stop. While an export runs a thin line sits just above the
    sidebar's main progress bar (`ExportProgressLine`), filled by photos
    finished and breathing for the one being written (added 2026-12-24,
    built, not seen running).*
  - *On hover a settings icon floats above the button (beside it on a day
    card, where the card's edge would cut it off) and opens the export
    settings as a popover. In the search row hover does not reach the
    button (neither `onHover` nor `onContinuousHover` fired; cause not
    found), so the icon is always shown there.*
  - *Export always makes a copy; the source is never moved or changed and
    an existing name is never reused.*
  - *Default JPEG at quality 92. Formats: JPEG, PNG, TIFF 16-bit, and HEIC,
    WebP, AVIF written by ImageMagick with the camera's EXIF; the server
    lists the ones its build can write (`ToolDescriptors.export_formats`).*
  - *Settings › Export (asked 2026-12-24): a section of its own in
    Settings holding the same export settings as the popover
    (`ExportSettingsPanel(embedded:)`) and the two export control
    switches, which moved there from Settings › Advanced. Built, not
    run.*
  - *Export control, two switches in Settings › Export (decided
    2026-12-24): "Allow choosing quality and resolution (DPI)", on by
    default; off hides both and every export uses the default quality and
    the source's own resolution. "Allow exporting source files", off by
    default; on adds an "Edited picture / Source file" choice, and Source
    file copies the original byte for byte under its own name.*
  - *DPI is a tag only: EXIF X/YResolution, the JFIF header, PNG pHYs, the
    TIFF tags. Nothing is resampled (my choice; the owner has not
    confirmed it).*
  - *Folder: Pictures until another is chosen. When the folder is missing
    or not writable the settings icon is drawn on the button and the click
    opens the settings.*
  - *A photograph with no edits is exported as `<stem>.<ext>`, no "-edit".*
  - *Catalogue (asked 2026-12-24): exporting never adds a file to the
    catalogue. An export written inside a media location is found by that
    location's next scan like any new file there; the settings panel says
    which of the two applies (`ExportSettingsResponse.watched_location`).*
  - *Overwrite (asked 2026-12-24): "Replace files of the same name" in
    the export settings, off by default (`ExportRequest.overwrite`). The
    new file is written beside the old one and renamed over it, so a
    failed export leaves the old file. Never replaced, whatever the
    switch says: the source itself, a photograph of the catalogue, a
    folder; the export then gets " (2)".*
  - *Groups (asked 2026-12-24): what a day's or a search's export takes
    from each duplicate group, a choice in the export settings stored as
    `ExportSettings.scope`: "representatives" (one photo per group),
    "distinct" (the representative and the members that are not
    duplicates at the current duplicate threshold; the default), "all".
    "Above the duplicate threshold" was read as: distance from the
    representative above the IDENTICAL slider's value, i.e. not a
    duplicate, the same rule a bulk eject uses
    (`DuplicateEligibility`); the owner has not confirmed that reading.
    A photo in no group is always exported, the viewer's export ignores
    the choice, and a group whose representative is not in the list (on
    another day, outside the search, ejected) gives its first photo.
    The rule is `ExportSettings.select`, tested in
    `ExportScopeTests.swift`; not run in the app.*
  - *Settings in the database (asked 2026-12-24): one JSON value,
    `export.settings`, in the catalogue's `user_settings` table, through
    `GetExportSettings` / `SetExportSettings`. They belong to the
    catalogue. The app keeps a copy (`ExportSettingsStore`), reads the
    catalogue's before each export and when a panel opens, and a
    catalogue with nothing stored starts from the app preferences of
    before the move. Server and build tested; the app side (first-time
    carry-over, the panel) has not been run.*
  - *Open: whether day and search buttons should export a selection
    instead of everything (the day view has single selection only today);
    the owner's list had one more empty item under export control; the
    server stores the switches and does not enforce them; no
    ICC profile is embedded in any format; ⇧⌘E and the two switches were
    not exercised in the trial.*

- **SPEC-3 — the specification grows after release without breaking recipes.**
  *Discussed 2026-12-20, implemented 2026-12-21
  (`docs/todo_pipeline_spec.md` §5c holds the rules). A pipeline lists what
  it needs (`requires`: `tool.<id>@<n>`, `mask.<id>@<n>`, `blend.<mode>`,
  `signal.<id>`, `field.<path>`); export writes the list; import refuses a
  recipe that needs something the build lacks and says what, whether or
  not the file lists it (before, an unknown tool was imported and did
  nothing). Decided 2026-12-21: refuse with a clear reason; steps are not
  skipped and there is no `optional` flag. `DescribeTools` returns the
  server's `features`, environment and minor version. The six rules for
  changing the specification (additive minor versions, optional condition
  values, no change of output under one parameter version, v2 only for a
  break, vectors never edited, the API lock) are written down. In the app,
  built 2026-12-27 and seen in the trial app the same day (two files
  imported at once, one of them needing a tool and a feature this build
  lacks): the import result names
  each file, shows a refused recipe's reason in full, and marks the ones
  refused for something the server's `features` lack as needing a newer
  Vurio (read from the file's `requires`); a file written for a later
  minor version says so. Not done: `kMinor` stays 0 until the first
  release.*

- **CAP-1 — more for a programmable recipe to decide on, branch through and
  do.**
  *Discussed 2026-12-20. Today: 24 tools, 11 mask sources, 18 blend modes;
  global tone, colour and finishing are covered. Listed by what each adds
  to programmability, in the suggested order: condition inputs, recipe
  parameters, local tone and lens tools, LUT. Every addition follows the
  SPEC-3 rules. Nothing is built.*
  - *CAP-1a, condition inputs (new facts, little image code; the most
    programmability for the work). First part implemented 2026-12-22,
    uncommitted, not tried in the running app
    (`docs/todo_pipeline_spec.md` §4.1 lists the values, §7 what is left
    and why):*
    - *File facts, built: `source.width`, `height`, `orientation`,
      `is_raw`, `capture_time` (a CEL timestamp on the camera's clock).
      Lens model was already there.*
    - *Content facts: `content.faces` built (the face scan's count).
      Built 2026-12-27 (#115; run in the trial app the same day: the
      condition editor lists the four values with their numbers; a
      step with `content.sky > 0.02` is on for a photograph of zebras
      under an open sky, 0.31, and off for an indoor RAW whose only sky
      is painted on a wall, 0): `content.sky`, `content.people`, `content.subject`, each the
      share of the picture it covers, 0 when looked for and not found.
      Sky and people are the prompt model's own response to "the sky"
      (counted from 0.5) and "a person" (from 0.3); the people mask's
      model is not used, it marks an animal as readily as a person. The
      subject is the platform's detector alone. Thresholds tried on
      copies of the 120 exports photographs (`todo_pipeline_spec.md`
      §4.1 has the numbers, §7 what was not tried).*
    - *Histogram facts, built: `scene.shadows`, `scene.contrast`,
      `scene.colourfulness` (highlight clipping was already there).
      Built 2026-12-27 (same branch): `scene.sharpness`, the width of
      the picture's sharpest edges on a 2048 px decode.*
    - *The four values of 2026-12-27 cost a decode or a model run each,
      so they are measured only for a pipeline whose conditions read
      them, once per photograph, and remembered while the server runs.*
    - *Place and time facts, not built: daylight or night needs UTC and
      the capture time has no time zone; indoor or outdoor needs a
      classifier (the stored CLIP embedding could serve).*
    - *The app's condition list shows the new values; a time inserts as
      `source.capture_time.getHours()`.*
  - *CAP-1b, the language:*
    - *Recipe parameters, built 2026-12-25 (the knob sliders run in the
      trial app 2026-12-27: Warm Vignette's two knobs move its steps and
      the picture; spec
      `todo_pipeline_spec.md` §5d): a pipeline lists up to 8 parameters
      (`id`, `label`, `min`, `max`, `default`) and a step's value follows
      one through a driver (`{"param": id, "points": …}`), as it would a
      scene signal. `ApplyRecipe` takes values; `SetChainParameters`
      moves a knob of an applied recipe afterwards. The app shows an
      applied recipe's knobs as sliders when its row is selected. A new
      requirement name, `spec.parameters`, lets a build without them
      refuse such a recipe. Example:
      `spec/pipeline/v1/examples/parametric_print.vurio-pipeline.json`.*
    - *Tried on six of the owner's exported photographs (copies), each
      rendered at the defaults and with each of the five knobs at both
      ends: every render moved the way its knob says (`VURIO_PARAM_PHOTOS`
      live test in `test_recipes.cpp`). The sliders in the app have not
      been run.*
    - *The four packaged recipes have knobs (2026-12-25, uncommitted):
      Mono (Strength, Tone), Soft contrast (Contrast, Colour), Warm
      vignette (Warmth, Vignette), Cine Tungsten 800 (Halation, Tint,
      Grain, Vignette). Their defaults give the values they shipped with.
      Every knob at each end changed the render on two of the owner's
      photographs (copies). The ranges and curves are a first guess, not
      tuned by eye.*
    - *A condition reads a parameter, built 2026-12-27 (spec §5d):
      `"when": "params.grain > 0.5"`, alone or with the photograph's
      values. Checked against the recipe's parameters on save and import;
      answered on apply after the knobs are set, and again when a knob is
      moved (`SetChainParameters`, which now takes the photograph).
      Requirement name `spec.parameters.conditions`; 9 conformance cases
      added.*
    - *In the app, built 2026-12-27 and seen in the trial app the same
      day on "Finish by light" from the example file (the vignette came
      on with the Look knob past the middle and went off again below it,
      the saturation followed the knob): a slider
      whose value follows a knob carries a dial mark naming the knob,
      with "Stop following"; the condition editor lists the recipe's
      knobs as `params.<id>` and answers again when a knob moves.*
    - *Not built for parameters: making or editing parameters in the app
      (they come from a pipeline file), and setting knobs in the recipe
      browser before applying.*
    - *Computed values: a parameter given as a CEL expression returning a
      number (deferred at SPEC-1 in favour of drivers; the driver editor
      cannot show an arbitrary expression).*
    - *Recipes calling recipes, built 2026-12-27 (spec §5f): a step whose
      tool is `recipe` names a recipe in the library and may set its
      parameters. Applying the caller puts the called recipe's steps in
      the call's place: its knobs end at the call, its geometry is left
      out, the call's condition is carried by each step. A missing
      recipe, a circle, more than 4 deep or an unknown parameter refuses
      the apply. Requirement `tool.recipe@1`. Not built: a caller's knob
      driving a called recipe's parameter, the called recipe's knobs
      staying live on the photograph, anything in the app to add a call
      or to show that a recipe runs another.*
    - *Choose-one branches, built 2026-12-27 (spec §5e): a branch may
      carry `"choose": "first"`; of the branches of one fork that carry
      it only the first whose condition holds is applied, and one with
      no condition is the "otherwise". Beside today's "every branch that
      holds", which stays for branches without the key. Requirement
      `spec.choose`. Not built: a control in the app to make a branch a
      choosing one (it comes from a pipeline file).*
    - *Tried 2026-12-27 on a trial server with ten of the owner's
      exported photographs (copies; 8 JPEG, 2 RAW): the example
      `choose_and_call.vurio-pipeline.json` imported, applied at two knob
      positions and the knob moved afterwards. Every photograph got the
      called recipe's steps, exactly one branch (the one its brightness
      asks for) and the vignette only past the middle of the knob. No
      photograph of the ten was dark enough for the "dark" branch; that
      one is covered by the unit test only.*
  - *CAP-1c, masks: depth range, edges, hue/saturation/luminance combined
    in one source, a mask taken from another branch's result. LAYER-1 is
    the large version of this.*
  - *CAP-1d, tools:*
    - *Local tone: shadows/highlights and texture built 2026-12-27 (see
      CATCHUP-1 below). Not built: tone mapping as one tool; local
      contrast is the existing Clarity.*
    - *Lens: distortion, chromatic aberration, lens vignetting removal;
      naturally conditional on camera and lens.*
    - *Colour: 3D LUT built 2026-12-27 (see CATCHUP-7 below). Not
      built: colour-space conversion, split toning, selective colour.*
    - *Detail: deconvolution sharpen, texture, AI denoise and upscale as
      chain steps (today export-only; see the deferred entry below).*
    - *Film effects as single tools: halation, bloom, light leak, chromatic
      fringing. Halation is a three-step branch today; one tool is simpler
      to drive.*
    - *Retouch: inpaint or heal, defringe. Lower priority; hard to make
      conditional.*
    - *Geometry: auto straighten, auto upright, aspect-aware crop; needs a
      condition input for tilt.*

- **SPEC-1 — a published specification for the processing pipeline.**
  *Discussed 2026-12-18 (claude.ai chat "Vurio image pipeline layers").
  Goal: the pipeline is expressed as a specification that people and AIs
  can both read and check, and that can be shared across instances or
  across completely different software stacks. Most users are expected to
  have an AI write it. Decisions taken:*
  - *Storage and interchange stay JSON, shaped as a node graph (`nodes[]`
    plus `edges[]`): branch, split into layers, merge is a graph, not a
    tree.*
  - *Validation by JSON Schema generated from the node definitions, so an
    editor can autocomplete and a typo fails at load, not at run time.*
  - *Conditions are CEL (Common Expression Language) strings inside the
    JSON, e.g. `"when": "layers.sky.clipped_pct > 2.0 && source.iso >= 3200"`.
    Chosen because it needs no build step (parsed and type-checked at load),
    reads plainly, cannot loop or have side effects, and has implementations
    in several languages. No DSL of our own.*
  - *A Vurio CEL environment spec is published beside the schema:
    declarations (the variables `source`, `layers`, `group` and the custom
    functions such as `mask_iou()`, `layer_stat()`), conformance vectors
    (JSON cases, input → expected result) that any stack can run to prove
    it agrees, and CEL standard library only plus the declared functions.*
  - *Optional authoring layer (CUE or Pkl compiled down to JSON) only if
    templates and reuse are needed; raised, not decided.*
  *Spec: `docs/todo_pipeline_spec.md`. Decided 2026-12-20: the spec replaces
  the recipe format only (a photo's saved edit and the engine are
  unchanged; conditions are answered on apply, like drivers); CEL runs on
  cel-cpp; drivers stay; the file is a flat `nodes` + `edges` graph.
  Implemented 2026-12-20, not tried by the user; 1e run in the trial app
  2026-12-27 on a step (a refused condition shows its reason, a false one
  switches the step off with an IF mark that survives a restart, a true one
  offers "Switch on"; a branch's "Only if" shares the view and was not
  run). Found and fixed there: `source.iso`, shutter, aperture, focal
  length and the camera names never reached a condition or the scene
  signals, because the row lookup by path did not read those columns. 1a CEL
  engine, environment v1 and 26 conformance cases in `spec/pipeline/v1`;
  1b the `vurio-pipeline` file format (export, import, starters) with its
  wiring rules; 1c the generated JSON Schema; 1d `when` checked on save and
  import and answered on apply. 1e the app: "Only if" on a step or
  branch in the inspector (checked by the server, answered for the open
  photo) and an IF mark in the chain list. Conditions are answered again when a
  chain or tool is pasted onto another photo.*
- **SPEC-2 — maintained specs for the API endpoints.**
  *Asked for 2026-12-18 with SPEC-1. Decided 2026-12-20: the gRPC
  definition is the specification (no OpenAPI, no HTTP API), and the
  pipeline services come first. Implemented 2026-12-20 for
  `AdjustmentsService`, `RecipesService` and `PreviewService`
  (`spec/api/v1/README.md`): every call, message and field described in
  `src/api/dedup.proto`; `reference.md` and `api.lock.json` generated from
  it; JSON and CEL fields tagged with the pipeline schema definition or
  environment they follow (`$defs/chain` and `$defs/document` were added to
  the schema for this); `ApiSpecTest` fails on a missing description, a
  stale generated file, a change that breaks a client, or server output
  that does not validate.*
  *The other seven services done 2026-12-27 (container 6): pairing,
  config, media locations, duplicates (days, ejects, search, people),
  maintenance, media and catalogues are described from their handlers,
  431 descriptions; the reference page and the lock now cover all ten
  services (93 calls and 141 messages; 32 and 62 before), enums and
  their values included (`DuplicateGroupUpdate.UpdateType`). A
  description says what the server does today; where that looked like a
  fault it is listed under API-FIX-1 and left alone.*
- **API-FIX-1 — the API and its spec are enough for an agent to write an
  edit that fits; faults seen while describing the API.**
  *Owner's objective, 2026-12-27: "when the specs are provided to an AI
  agent, it should be able to use the specs to make a toolchain that fits
  what the user wants to do."*

  *First part built 2026-12-27 on branch `api-fix-1`. How it was
  measured: agents were given `spec/` and nothing else, and a wish in a
  user's words (a landscape recipe with one knob; a faded film look; find
  a photo, fix its lens, straighten, crop 16:9, brighten, export). Each
  wrote a file or a chain and listed where it had to guess. What they
  wrote was then run on a trial server.*

  *What the first round showed: all three results were accepted and
  rendered as asked, so the format was sound, but every direction was a
  guess (which sign is warmer, which way a turn goes, what a crop is a
  fraction of), the wiring rules were in a design document outside the
  folder, a file could not be checked without storing it, an import did
  not say what id it stored, and nothing said how to connect.*

  *Built:*
  - *Every tool, parameter, mask source, blend mode and signal has a
    description in words: unit, direction, what leaves the picture
    unchanged, when to choose it over a neighbour
    (`assets/tool_help.json`, written from the code by reading each
    tool). The schema publishes them and `DescribeTools` sends them
    (`ToolDescriptor.description`, `ParamSpec.description`).
    `ToolHelpTest` fails for anything published without one. Checked on
    a picture: temperature, tint, hue, quarter turns, straighten angle.*
  - *`spec/README.md` (where to start), `spec/pipeline/v1/README.md` (the
    format, wiring, masks, conditions, knobs and drivers, `requires`,
    what the format cannot do), `spec/api/v1/README.md` (connecting, how
    to tell whether a call worked, the calls in order, the edit
    document, the straighten-and-crop arithmetic). A new example,
    `landscape_punch`, is the first agent's own file.*
  - *The definition is published as `spec/api/v1/dedup.proto`, and a test
    refuses any file under `spec/` that names a path outside it. The
    maintainer's notes moved to `docs/api_spec_maintenance.md`.*
  - *`ImportRecipes`: `check_only` checks a file and stores nothing
    (outcome "valid" or the reason); every outcome carries `recipe_id`; a
    refusal names the node by the id its author wrote.*
  - *Schema corrected where it disagreed with the server: `feather` has
    its maximum (0.5), `requires` lists all its names.*

  *Second round, a fresh agent with the new folder ("Evening portrait":
  cooler, background darker but not the subject, skin softened where
  there are people, shadows lifted only when dark, grain following ISO,
  two knobs; and a 2 degree counter-clockwise straighten with a 4:5
  crop): no direction was guessed, each came from a quoted sentence. The
  file passed `check_only`, imported, and on two trial photographs did
  what was asked (a stork kept bright against a darkened lawn; a
  seascape with no subject only cooled and grained; the grain's amount
  differed with each file's ISO). It caught one mistake of mine in the
  new guide (what a missing value reads as), since corrected.*

  *Third round, 2026-12-27 (branch `spec-gaps`).* **Built:** a `skin`
  mask (the people detection, kept where the picture is skin coloured,
  brightness divided out; no new model) and `scene.monochrome` (true for
  a grey or toned picture: colour left after each tone band's mean tint
  is taken away, under 0.85 in Lab; measured on twenty trial photographs
  in grey, sepia, split-toned and quarter-saturation versions). On trial
  copies: a lit face and neck taken with the shirt, hair, glasses and
  sky left; a face in deep shade taken unevenly; a kangaroo and a
  black-and-white portrait untouched; the portrait read as monochrome
  and five colour pictures not.
  **Tried by three agents holding only `spec/`:** hand-drawn masks
  ("Window light portrait": a gradient, an oval, a brush stroke, a range
  of tones, one area subtracted from another), a look-up table the agent
  made and carried in the file with a knob on its strength ("Teal and
  amber"), and two recipes in one file, one running the other, with
  `skin` and `scene.monochrome` ("Family album"). All three imported and
  rendered as asked on trial copies; the black-and-white portrait
  skipped the warmth and the grain, the photograph with nobody in it
  skipped the skin branch.
  **A fault it found:** the first file was refused. A branch that forks
  from the merge before it (one masked change after another) was read as
  a node used twice, although it is what two splits in a row are written
  as: a recipe with two splits in a row could be exported and not
  imported again. Fixed in the reader, with a test.
  **Spec changes from their reports:** the wiring rule says what forking
  from a merge means; a section on carrying a look-up table (the step's
  description said "a hash", the file says "a name"); what a recipe call
  can and cannot take, and that order in a file does not matter; `skin`
  among the masks; the rendering document maps splits and lanes to forks
  and merges and no longer points outside the folder; two of the agents'
  files are published examples.

  *Still open for an agent:*
  - ***Reaching a running Vurio.** The server has one client, the app;
    a second is answered BUSY, and the build check wants the app's own
    version and commit. An agent can write a file for the user to
    import, or drive a server of its own. Working beside the app is not
    designed: see "Needs the owner".*
  - *A value follows one signal or one knob, not both.*
  - *A knob cannot be passed to a recipe that is called: `values` are
    fixed numbers. An agent asked for it put the called recipe in a
    branch and its knob on the merge's strength, which is the same only
    while the called recipe's knob does nothing else.*
  - *`skin` finds nothing in a black-and-white photograph, and is patchy
    on skin so underexposed it has gone grey.*
  - *A brush stroke's keys (`r`, `p`, `e`) are in prose only: the schema
    cannot catch a misspelt one.*
  - *Search is one free-text query: no structured camera or date
    filter, no score, no camera in a result. An agent asked to "find the
    photo of the cake" has to open thumbnails.*
  - *`SetAdjustments` takes no expected revision: last write wins.*
  - *The size of the canvas after a straighten is not published to the
    pixel (the guide tells authors to leave half a percent).*
  - *The app does not show the new descriptions (tooltips on the
    sliders would be the place).*

  *Faults fixed the same day (each with a test):*
  - *`StartDatabaseIntegrityCheck` removed the records of every file it
    could not see, so a check run with a drive unplugged emptied that
    drive's part of the catalogue. A file whose volume is not mounted,
    or whose location's folder cannot be read, is left alone and counted
    in the new `files_unreachable`.*
  - *`EjectErrors` took files that were only queued or held back. It
    takes what `ResetErrors` would retry.*
  - *A restore never replaces a file (`UndoEjectDuplicates`,
    `UndoEjectErrors`, `UndoEjectIgnored`, and the restore inside
    `DeregisterLocation`): with something at the original path the
    ejected file stays where it is with its record, and the reply says
    why. The bulk undos skip a drive that is not connected
    (`skipped_unavailable`) and give the last failure's reason whenever
    a file failed.*
  - *`DeregisterLocation` for a path that is not registered: read again,
    it answers `success` true and changes nothing (a test holds this);
    the published text said false and is corrected.*

  *Found 2026-12-27 by reading the handlers for SPEC-2; none of the
  rest was run to confirm it and none is fixed:*
  - *`UndoEjectDuplicates` with `undo_all` takes every eject record whose
    path contains "/ejected_"; a file gone from disk has its eject
    record deleted (it now says so in the reply).*
  - *`ChangePath` does not move the edit rows
    (`AdjustmentStore::onFilePathChanged` is called only from
    `RegisterLocation`'s own path update), so edits may not follow a
    relink.*
  - *With `media.image.transcoding.enabled` false, `GetPreview` answers
    "Preview generating" for ever: the queued job does nothing and sends
    no event.*
  - *The duplicate update stream only ever sends RELOAD: ADDED and
    UPDATED are built but the finder never calls the callback, DELETED
    has no sender. `DuplicateFile.resolution` is never filled.*
  - *`GetDuplicateGroups` pages can come back short: groups with fewer
    than two members are dropped after paging while the totals count
    them.*
  - *Success flags disagree: an empty `EjectDuplicates` is false, an
    empty `UndoEjectDuplicates` true; `ChangePath` is true only when no
    file failed, `LocateMissingFile` when at least one worked; the bulk
    ejects are true with a non-zero `failure_count`. Neither eject call
    checks that a catalogue is open.*
  - *Unknown ids: `SetFaceClusterHidden` answers success;
    `NameFaceCluster` with a name creates the person and then fails.*
  - *`GetConfigRequest.key` is never read (every setting is returned);
    `UpdateConfigRequest.value_json` is plain text, not JSON;
    `UpdateConfig` gives one error text for three different refusals.*
  - *`CatalogueActionResponse`: the embedded catalogue's `current` is
    always false; `CurrentCatalogue.notice` is sent on every call until
    the server restarts.*
  - *`GetPreview` and `GetThumbnail` set `render_revision` in a reply
    that gRPC drops because the status is not OK; "preview_full" events
    carry no revision; a full-size render trimmed from the queue gets no
    event; a thumbnail cancel with size 0 matches nothing.*
  - *`ResetErrors` knows its count and does not report it;
    `IntegrityCheckStatusResponse.progress` returns to 0 after 100 and
    `groups_removed` can count a group twice;
    `ClearCachesResponse.disk_cache_cleared` is the preview cache.*
- **LAYER-1 — branch the image into layers, so conditions and tools can
  apply to parts of the picture.**
  *Discussed 2026-12-18. Today conditions see only the source and its
  properties (ISO, camera model). Extend the branching tool to create
  layers: sky, deep background, near background, subject, occlusions; the
  user adds or removes layers to get as many branches as they want. Needs a
  feasibility-and-limits check first. First look from the chat:*
  - *Feasible: depth bands from a monocular depth model (sky needs its own
    segmentation), subject from saliency or person/object segmentation,
    occlusions from depth combined with the subject mask, user-defined
    layers from a text-prompted segmenter.*
  - *Limits: soft alpha mattes at hair and foliage or halos appear; layer
    weights must sum to 1 at every pixel; blur, denoise and sharpen must
    process with padding and mask only at merge; run models small and
    upsample masks edge-aware against the full-resolution image; a
    practical cap of about 5–8 layers.*
  - *Once layers exist a branch can test its own layer's statistics ("if
    the sky layer is clipped, recover highlights").*
  *Open: a benchmark of depth, segmentation and matting on a 24 MP image on
  both hardware targets (see LAYER-2).*
- **LAYER-2 — use duplicate groups to check that layers were extracted
  correctly.**
  *Discussed 2026-12-18. Shots of the same scene should give about the same
  layers, so a photo whose masks disagree with its group was probably
  extracted wrong; the user can let the tool review groups. Checks: align
  the group's photos, warp masks to a common frame and score overlap (IoU);
  depth sanity (sky farthest, occlusions nearer than the subject); compare
  embeddings of each layer's crop to catch swapped layers; low-confidence
  pixels as hints for where to look. The perceptual hashes already computed
  for dedup can key a mask cache so near-duplicates reuse a mask.*
  *Hardware targets decided: Apple M3 and up, RTX 4070 and up; no CPU-only
  tier. Suggested stack: export each model once to ONNX, run on Core ML on
  the Mac and TensorRT (or ONNX Runtime CUDA) on the PC, FP16; a small
  depth model (e.g. Depth Anything V2 Small), a light promptable segmenter
  (SAM 2 tiny or MobileSAM) plus sky and subject models, a small matting
  model, DINOv2 or SigLIP small for embeddings. The 4070's 12 GB is the
  budget to plan against.*
- **AUTO-1 — one-click enhance: an Auto button in the viewer's Chain header
  measures the photo as it looks now and adds one "Auto" row of ordinary
  tools (denoise, white balance, levels, contrast, saturation, sharpen),
  each only when the photo needs it; pressing it again replaces the row.**
  *Implemented 2026-12-20. Tuned 2026-12-27 (unattended run, container 9,
  #111) on the 119 exported photographs and the 88 RAW files (ARW, CR2,
  DNG, RAF; NEF, ORF, RW2, CR3 and the rest not checked: the archive has
  none), every photograph looked at before and after on contact sheets.*
  *What the first version did wrong on them, and what was changed:*
  - *Lawns went brown and ponds purple: dull green was read as grey
    under green light. White balance now trusts near-grey pixels first,
    dull ones only when they lean along the blue-amber axis, and never
    takes green out of a picture that is largely green things. It ran on
    92 of the 119 photographs before and runs on 19 now.*
  - *Every hazy or airy picture was darkened (the median pulled to
    mid-grey). The midtone now puts the median back after the black
    point is taken, lifts only a plainly dark picture and eases only a
    very bright one.*
  - *Nine in ten got more colour: "weak" was set above what real
    photographs measure. It is the palest tenth now.*
  - *A black frame was stretched into a picture of its noise; pure black
    borders passed for shadow; a toned black-and-white picture would
    have lost its tone. All three are left alone.*
  - *A RAW that is not open in the viewer (every photograph of a strip
    selection but one) was measured on the camera's embedded JPEG and
    corrected as developed: a different picture for 8 of the 88 (Fuji
    RAF, an iPhone DNG). It is developed first now.*
  - *Denoise at ISO 6400 left skin like wax at full size; it is lighter.*
  - *After a recipe, Auto undid the look (cooled "Warm vignette", lifted
    and smoothed "Cine Tungsten 800"). Decided by the agent: a step is
    left out when the chain already has one of its kind before Auto's
    place, and a replaced Auto row is measured at its own place, so what
    was added after it stays on top of it.*
  *The multi-photo path was exercised on a trial server through the
  server's calls (24 photographs one after the other, 16 eight at a time,
  one photograph four times at once: one Auto row each). Checked in
  the trial app 2026-12-27 on copies of the photographs #111 names: a
  lawn (Levels and Sharpen, the grass still green), Auto pressed twice
  (one row), a dark room in a DNG lifted, Auto after "Warm vignette"
  (no white balance) and after "Cine Tungsten 800" (nothing to add, and
  the message says why), a black frame (no row), and a strip selection
  with two RAF files never opened (each got its row; the one opened
  afterwards is not washed out). Open: Auto's messages go to the status
  bar, which the viewer covers, so they are seen only after leaving the
  viewer and a press that adds nothing looks dead; denoise and sharpen were judged on three full-size
  crops only; a photograph Auto has nothing to say about is counted as
  "failed" in the message after a strip selection; whether Auto should
  instead correct the photograph under a look is the owner's (see "Needs
  the owner"). Not built: straighten/level (the server has no horizon
  detection; the crop tool's auto-straighten runs in the client).*
  No spec document; the design is the header of
  `include/adjustments/auto_enhance.hpp`. To see what it does to a set:
  `scripts/trial_tools/auto_report.py` (through a trial server) and the
  `AutoEnhanceCorpus` report in `tests/unit/test_auto_enhance.cpp`.
- **CAT-1..5 — catalogues: a library is one folder (database, caches,
  imported photos), the app knows several, and dropping photos on the app
  imports (copies into `vurio/<day>/`) or links them.**
  *Designed and implemented 2026-12-19 (CAT-1..5), merged to main 2026-12-20
  with the Catalogues card in Settings (one group per catalogue holding its
  media locations) and a default catalogue (the one a launch opens). Left
  open until the owner has tried it: drag and drop, the delete confirmation
  and the "catalogue could not be opened" alert were not exercised in the
  running app; a large import shows no progress; "already imported" is
  judged within the day folder only.*
  *2026-12-24 (asked by the owner, on branch `export_control`, built, not
  run): when the default catalogue's folder is gone, the catalogue opened
  or created from the "could not be opened" alert becomes the default, so
  the alert asks to locate the lost folder once and not at every launch.
  A default that is only open elsewhere ("in_use") stays the default. The
  lost catalogue stays in the list as "Folder missing" and can still be
  located from Settings.*
  Spec: [todo_catalogue.md](todo_catalogue.md).
- **LOOK-1..6 — film looks built from generic tools and driven by the scene
  (800T as the reference): light tools, colour tools, the recipe, then
  per-photo signals, parameter drivers and the link-by-example UI.**
  *Designed and implemented 2026-11-23 (LOOK-1..7; 7 = an applied recipe
  is one collapsible row). One open point: a
  recipe applied to a RAW before its preview exists resolves against the
  stand-in base (spec, LOOK-4).*
  Spec: [todo_film_looks.md](todo_film_looks.md).
- **PLACE-4 — setting facts: "waterfront", "beach", "lake", "mountain" as
  geo filters with at/near distance semantics, backed by GeoNames feature
  codes plus Natural Earth shoreline distance.**
  *Designed and implemented 2026-09-19 (with PLACE-1/2, uncommitted).*
  Spec: [todo_place_search.md](todo_place_search.md) §9.2.
- **PLACE-3 — opt-in online place lookup (Apple MapKit / Nominatim) in the
  client only, gated by explicit consent; Settings › Places; inline prompt.**
  *Designed 2026-09-19; provider order, coordinate precision, consent surface
  and consent-flag ownership deliberately deferred by the user.*
  Spec: [todo_place_search.md](todo_place_search.md) §7.

- **OFFLINE-1 — disconnected media, the remaining parts: a volume watcher
  that pushes availability changes, and a relink prompt when a drive comes
  back at a new path.**
  *Started 2026-06-11. Built: per-location availability from the mount table
  (`MediaAvailability`), `is_available` on the group and day APIs, the
  etched "Locate" mask on unavailable tiles, `LocateMissingFile`, eject and
  restore skipping disconnected files (`skipped_unavailable`), remap
  carrying `ejected_files_history`. Built 2026-12-27 on
  `offline-watcher` (#106) and checked in the trial app the same day
  with a disk image registered as a location, unmounted and mounted
  again under another name (probe 6 of 6, the prompt, Relink, the
  location's new path in the catalogue): (1) `VolumeWatcher`
  reads the mount table every 3 s and pushes a volume that came or went
  once two polls agree ("availability" on the media-ready stream);
  checked with a disk image beside a trial server. The app already
  refreshed on this Mac's own mount notifications, so it uses the
  server's event only when the server is on another machine. (2) On a
  mount, each disconnected location is probed on the new volume (20
  sampled files, name and stored size) and at four in five the server
  sends "relink_offer"; the app asks once and calls `ChangePath`. Open:
  the probe runs on the watcher's thread, so a volume that hangs on a
  file check would hold the watcher; found on the way: the app opened the server's event
  stream only when a picture had to wait, so a session showing cached
  thumbnails heard no events at all; it now opens at launch. The entry as written: Not built: (1) the mount-table
  poll-and-diff watcher (every 3–5 s, debounced) pushing changes to the app,
  so today a tile's state changes only on the next fetch; (2) on a new
  volume, probe it against disconnected locations and offer to relink when
  at least 80 % of a sample matches; (3) the same badges and Locate flow in
  `web_ui`, if the web client is still a target (untouched since
  2026-07).*
  Decisions taken then: availability is per location and never a per-file
  `stat` (a hung network mount must not block); a located file is accepted
  on file-size match, with the remap's 80 % sibling sample as the real
  guard. No spec document.
- **VIDEO-1 — video support: scanning, frame extraction, thumbnails and the
  day view for videos; faces in video come last.**
  *Not designed. Videos were switched off on 2026-07-23 (photos only:
  `media.video.*` false, the day view excludes them) and the server has no
  frame-extraction machinery. Face recognition in video was deferred on
  2026-08-24 as the tail of this program, not as face work.*
- **RAW-LOOK — read the camera's own adjustments from a RAW file (film
  simulation, in-camera tone settings) and offer them as a starting
  chain.**
  *Raised 2026-11-28 as a possible later task when FULLRES-1 decided that a
  RAW is always developed from sensor data and never shown from its embedded
  JPEG (Fuji bakes its adjustments into that JPEG). Not designed.*
- **PORT-1 — Windows and Ubuntu builds.**
  *Stated as the direction on 2026-09-06 (BROKER-1): the broker listens on
  TCP loopback for that reason and each server's own endpoint is meant to
  become `ipv4:host:port` where unix sockets are not available. Nothing
  else is designed; the Apple-only parts today are the SwiftUI app, Vision
  (face detection, subject mask) and CoreML execution.*

### Catchup

What the image processing needs to stand beside Lightroom Classic and
its alternatives (Capture One, DxO). *Listed 2026-12-25 from a comparison
made from general knowledge of those products against the 24 tools in
the build; raw decoding was not audited. None is scoped, designed or
built. Most important first; 1 to 4 close most of the everyday gap.*

- **CATCHUP-1 — local tone.** Shadows, highlights, whites and blacks
  that recover detail locally, and texture. *Same item as CAP-1d "local
  tone". Built 2026-12-27 as two chain tools (formulas in
  `spec/pipeline/v1/rendering.md` §6; design in pull request #113) and
  seen in the trial app the same day: both tools in the catalogue, their
  sliders, the picture following a drag (shadows +0.6 and highlights
  −0.5 on a backlit group, texture +0.8 on hay):*
  - *`local_tone`, "Shadows & Highlights": shadows and highlights are a
    gain decided by a pixel's surroundings (an edge-preserving base of
    the picture, the guided filter), so the detail in a shadow or a sky
    keeps its contrast and nothing rings at an edge; whites and blacks
    move the two ends by the pixel's own brightness. Nothing is clipped,
    so highlights held back bring values above white back under it.*
  - *`texture`: a band of detail between the finest and the coarse,
    with strong detail counted for less and nothing added beside a hard
    edge. Negative smooths. The app check found a pale halo around dark
    hair against a sky at +0.8 (the band was only compressed at an
    edge); fixed before the merge, and seen gone in the app.*
  - *Both work on encoded values and are the same at every working
    size. The app shows them from their descriptors like any tool.*
  - *Tried on a trial server with 18 copies of the owner's exported
    photographs (14 JPEG, 4 RAW), each rendered plain and at five
    settings and looked at: shadows lift without a halo at roof against
    sky, highlights come down evenly, texture brings out bark and fur
    (those sheets missed the halo above: none had a dark shape against
    a plain sky at a strong setting). Seen and left: a photograph
    opened again after the engine changed under the same edits shows
    its cached picture until a slider moves (a rebuild during
    development only; a released change of a formula raises the engine
    epoch); a strong shadow lift (+0.7) leaves
    the lifted area a little flat. A full-size export (11 megapixels)
    takes about 0.1 s more with either tool, as Clarity does. Sheets
    kept in `~/.vurio-trial/tone/tone-report/`.*
  - *Not built: the constants (1.25 and 0.75 encoded stops at full,
    whites 25 %, blacks 12 %) are a first choice judged on those
    photographs, not compared side by side with Lightroom; Auto does
    not use the tools; no packaged recipe uses them.*
- **CATCHUP-2 — hand-drawn masks.** Brush, linear gradient and radial
  gradient, with add, subtract and intersect. *Corrected 2026-12-26: the
  engine already has linear, radial and brush mask sources with add,
  subtract and intersect. What is open is how they compare in use with
  Lightroom's (drawing and editing them in the viewer); not checked.
  HEAL-1 needs the same surface to mark a spot.*
- **CATCHUP-3 — lens corrections.** Distortion, chromatic aberration,
  lens vignetting and defringe from lens profiles. *Same item as CAP-1d
  "lens"; the Lensfun database could supply the profiles.*
  *Built 2026-12-27 (container 14): a geometry tool `lens` ("Lens") that
  corrects distortion, lateral colour fringes and lens vignetting from
  ten numbers, measured on the picture before any crop or turn; formula
  in `spec/pipeline/v1/rendering.md` §6, vectors `lens/a`, `lens/b`. A
  chain holds the numbers, never a lens name, so it renders the same on
  a server without profiles. The numbers are set by hand (sliders in
  three groups) or by "Find" on the step's Profile row: the call
  `AdjustmentsService.LensProfile` finds the camera and lens the
  catalogue read from the file among Lensfun's calibrations (948
  cameras, 1,294 lenses) and returns the settings; when the file names
  no lens (every EOS 20D photograph of the owner's) the lenses that fit
  the camera at that focal length are offered to choose from. A lens
  calibrated on several sensor sizes gives each correction from the
  calibration nearest the camera's that has it.*
  *Run in the trial app the same day on RAW copies: a Sony RX100 VI
  file at 9 mm (heavy barrel distortion and black corners undeveloped)
  comes out with straight edges and filled corners, in the viewer and
  in a full-size export; a Fujifilm X-T4 file is matched by its lens
  name; an EOS 20D file offers 92 lenses and takes the one chosen; the
  step survives a restart, and undo and redo take it away and bring it
  back. Sliders whose step is finer than a hundredth now show the
  decimals they move in (the colour-fringe values read "+0.00").*
  *Dependency (run rule 5): the Lensfun 0.3.4 database, CC BY-SA 3.0,
  shipped as `assets/lens_profiles/lensfun.json` and embedded in the
  server; the Lensfun library is not used. The licence asks for credit
  and that the adapted data stays under it: the README beside the file
  carries both. The app has no acknowledgements page to show the credit
  on; that is open.*
  *Open: defringe (purple fringes that are not lateral colour) is not
  built. A JPEG a camera already corrected (Fujifilm, Sony compacts) is
  corrected twice if the profile is applied to it: the app cannot tell
  and applies nothing by itself. A mask placed on the base is not moved
  by the step. Fisheye lenses get their profile's numbers but are not
  turned into a rectilinear picture. Between calibrated focal lengths
  the numbers are interpolated linearly (Lensfun uses a spline). Not in
  the data: 5 `poly5` distortion entries and the `c` terms of 208
  colour entries. Profiles cannot be added by the user.*
- **CATCHUP-4 — retouching.** Spot healing and clone, generative
  remove, red-eye. *HEAL-1 is the generative part.*
- **CATCHUP-5 — raw development controls.** Camera colour profiles
  (camera-matching looks), highlight reconstruction, raw-stage denoise
  and sharpening with masking.
- **CATCHUP-6 — colour management.** A wide working space, soft
  proofing, HDR display output, and profiles read on the way in.
  *Built 2026-12-27 (container 13, #116): every export carries an sRGB
  ICC profile ("sRGB IEC61966-2.1", version 2.1, built in code:
  `ColourProfile::srgb()` in `export_renderer`, no file shipped and no
  new dependency), in JPEG, PNG, TIFF, HEIC, WebP and AVIF. There is no
  setting: the pixels are sRGB, so the file says so. Converted to
  Display P3 it differs from Apple's sRGB profile by at most one level.
  Run in the trial app the same day: a photograph exported with ⇧⌘E
  reads "sRGB IEC61966-2.1" in `sips` and ImageMagick.
  Still open: everything else in this entry, and the note below.*
  *Seen 2026-12-27 in the trial app: a JPEG that carries a profile other
  than sRGB (an Adobe RGB export) is shown as its profile says while it
  has no edits, and as if it were sRGB as soon as a chain renders it
  (the sea went grey-blue with one Sharpen step). The engine reads no
  profile on the way in; that belongs here with the profile on the way
  out.*
- **CATCHUP-7 — looks.** A calibration panel.
  *3D LUT built 2026-12-27 (container 13, #116): the chain step `lut`
  ("3D LUT") applies a `.cube` table of 2 to 65 points per axis,
  trilinear, on encoded sRGB values clipped to the table's domain; its
  strength is the step's own strength. Tables live in a library in the
  app database beside the recipes (`ListLuts`, `AddLut`, `RemoveLut`);
  a step names its table by a SHA-256 of its contents, so the same
  table is kept once whatever its name. A pipeline file carries the
  tables its steps name under `luts` (as `.cube` text) and an import
  stores them. A step whose table is not in the library leaves the
  picture alone and the app says "Missing table". Formula in
  `spec/pipeline/v1/rendering.md`, vectors `lut/a`, `lut/b`.
  Run in the trial app the same day: a `.cube` file added from the
  step's menu, the picture taking the look, half strength, an export
  with the look, the table removed ("Missing table") and added back.
  A fault found there and fixed: after a table was removed the viewer,
  the tiles and the stored full-size renders kept the look, because a
  chain's revision came from its settings alone. The revision now says
  when a `lut` step's table is missing; the library reports an add or a
  remove and the adjustment store re-keys the saved chains that name
  the table, drops their stored renders and publishes the change
  (`AdjustmentStore::onLutLibraryChanged`); the viewer takes a revision
  the server changed for the open photo.
  Open: 1D tables and tables made for log or wide-gamut input are not
  handled (a 1D file is refused); a photo's sidecar names the table but
  does not carry it, so a photo moved to another library loses the look
  until the table is added there; removing a table does not say which
  recipes or photos name it; tetrahedral interpolation.*
- **CATCHUP-8 — geometry extras.** Auto-upright, guided upright,
  auto-straighten from the horizon.
- **CATCHUP-9 — merges.** HDR bracket merge, panorama stitching, focus
  stacking.
- **CATCHUP-10 — editing many photos.** Sync settings across a
  selection, auto-sync, virtual copies, before/after split view.
- **CATCHUP-11 — output.** Print layout, watermarking, output
  sharpening per medium, export presets.
- **CATCHUP-12 — tethered capture.** *Least important outside a
  studio.*

### Deferred by decision

Discussed and deliberately left out. Listed so that they are not proposed
again without the reason.

- **ADJ-3 — analysis on edited pixels.** CLIP, duplicate detection and faces
  read the source pixels; an edit does not change what a photo matches.
  Deferred 2026-10-03.
  Spec: [todo_image_adjustments.md](todo_image_adjustments.md).
- **AI denoise and upscale as chain nodes.** CHAIN-7h shipped them as
  export-time finishing; an in-chain node was left for review if wanted
  (2026-10-12).
- **Face must-link and splitting a cluster.** FACE-3b built "not this
  person" (cannot-link) only; with no split operation there is nothing for a
  must-link to enforce (2026-08-24).
- **Pet identity.** No local pet embedder; a pet's name falls through to
  CLIP text search (2026-08-24).
- **A vector index for faces (`vec_face_index`).** Clustering is by
  in-memory centroids; the index waits for something that would read it
  (2026-08-23).

## Done

- **STRIP-1 — film strips resize to fill the available width on window resize.**
  *Reported 2026-08-24. Fixed in the list twice since, without this entry being touched: 2026-08-31 (897993f2, the document follows the list on a resize) and 2026-09-19 (62d1da7d, that code ran on scrolls only: a window resize changes the clip view's frame, not its bounds). 2026-12-27, `strip-fill-width` (#108): read again, no fault found; `StripFillWidthTests` (six tests on a window that is never shown) now holds the rows and their content to the list's width, and three of them fail when the 2026-09-19 observer is taken out. Checked in the trial app the same day: the window dragged by its corner from 1500 to 1027 and to 1633 points on VU, the sidebar hidden and shown, and BINNED at 1633 and 1092; every card reached the list's right edge each time. Not seen: a day with more tiles than fit, in a narrow window. Not covered: the viewer's strip.*
  The horizontal film strips (VU day strips and BINNED group cards) keep the
  width they were laid out with, so growing or shrinking the window leaves a
  ragged right-hand gap or clips the strip instead of reflowing. They should
  track the container's width and re-lay out the tiles to fill it whenever the
  window size changes.

- **EJECT-FOLD-2 — fold and unfold a day's ejects by hand.** *Planned 2026-12-26, decisions taken by the owner. Built 2026-12-27 and merged (#110) after the app check in the trial app: fold, a later eject beside the tile, the unfold button on the tile, the two controls in the viewer, VU following the viewer, the delay at nothing with its message, automatic folding off, and no control during a search. Taken by the agent: only the photos whose state changes are written, so an unfold restarts the delay of the photos it brings back and of no other; with the delay at nothing an unfold folds again at once, as decision (1) reads, and the app says so; the viewer counts the photos a fold would take from its own strip. Seen and left: the tile's tooltip still says "Click to restore" while the pointer is on the unfold button; the status bar cuts the long "folded again" message short; an ejected photo cannot be held in view in the viewer, so the selection jump after a fold is covered by its unit tests only.* Follows
  EJECT-FOLD-1.
  - **VU.** At the tail of a day's reel: where the day has ejected
    photos still shown on their own, a slim fold control (a tile's
    height, about a third of its width, a fold glyph and the count)
    that folds them into the usual tile. The tile gets a small unfold
    button in its corner on hover, which puts the photos back in the
    reel, dimmed, each with its own restore button. A day with both
    (something ejected after a fold) shows the tile, then the fold
    control.
  - **Viewer.** The same two controls in the control bar, for the day of
    the photo in view: a fold capsule with the count where the day has
    ejects shown on their own, and a small unfold button beside the
    restore-count capsule where it has folded ones. If a fold hides the
    photo in view, the selection moves to the nearest photo still shown.
  - Neither control shows while a search is active. BINNED is unchanged.
  - **Decisions.** (1) An unfold restarts the clock: the photos fold
    again after the delay in Settings. (2) One click acts on one day.
    (3) With automatic folding switched off in Settings the fold by hand
    still works, and an unfold then stays open for good. (4) Fold and
    unfold are not written to the audit trail (AUDIT-1): they move no
    files.
  - **Server.** Two columns on `ejected_files_history`, `manual_fold`
    and `unfolded_at`, so the state is per photo, kept in the catalogue,
    and gone when the photo is restored. A photo is folded if
    `manual_fold` is set, or if automatic folding is on and the delay
    has passed since `unfolded_at` (since the eject when never
    unfolded). A call `SetDayEjectFold(day, folded)` folds or unfolds
    every ejected photo of a day. `DayGroup` and `GetDayFilesResponse`
    carry `unfolded_ejected`, counted over the whole day like
    `folded_ejected`.
  - **App.** `DayGroupCard`, `DuplicatesCoordinator`, `ViewerView`,
    `ViewerViewModel`; reload through the `ejectFoldChanged`
    notification.
  - **Tests.** A fresh eject folded by hand, an old one unfolded, folded
    again after the delay, automatic folding off, state gone after a
    restore.
- **CHAIN-1..7 — tool chain: user-ordered processing nodes with bypass and
  per-photo persisted undo/redo, twenty tools (geometry, layer with blend +
  strength, raster), splits into masked lanes (gradients, luminance/colour
  range, brush, subject, people, faces, text prompt, SlimSAM refinement)
  merged back with blend + strength, recipes in the DB with file
  export/import, history snapshots, strip multi-select with batch recipe
  apply and export, export of a new JPEG/PNG/TIFF-16 file with EXIF carried
  over and optional AI denoise + ×2 upscale, all rendered by one in-process
  OpenCV engine in the server (the client has no pixel code).** Completed
  2026-10-12 on `feature/image_adjustments` (CHAIN-1..6 and 5b on
  2026-10-11, CHAIN-7a–7h on 2026-10-12), each step live-verified in the
  app. Kept decisions: spec §13; 7h shipped as export-time finishing
  (overturn at review if an in-chain node is wanted). The spec stays as the
  tool catalogue and licence record and is cited from the source headers.
  Spec: [todo_tool_chain.md](todo_tool_chain.md).
- **ADJ-1/2/4 — non-destructive crop + rotate (sidecar JSON beside the
  asset or in a per-location edits folder, `image_adjustments` table,
  render chain in `buildMagickArgs`/`computeDisplayDimensions`, viewer
  right-hand tool panel with straighten/auto-straighten/ruler, keep/delete
  at deregistration, spool for unreachable edits folders).** Completed
  2026-10-04 on `feature/image_adjustments`. ADJ-3 (analysis on edited
  pixels) deferred by decision. Spec:
  [todo_image_adjustments.md](todo_image_adjustments.md).
- **PLACE-1/2 — offline place names + place-name search.** Completed
  2026-09-19. `scripts/build_places_db.py` builds a 731 MB GeoNames gazetteer
  (9.08 M places, gitignored); `OfflineReverseGeocoder` names every GPS photo
  at scan time and in an integrity-check sweep (locality by population-
  discounted distance, park bbox containment, landmarks within 1.5 km, region
  and country from the nearest feature); `places`/`file_places` tables;
  search resolves "in bozeman" through places-with-photos ∪ gazetteer bbox;
  bare place names ("yellowstone waterfalls") are LLM-inferred bound filters
  with an empty-result retry; viewer shows the place label.
  Spec: [todo_place_search.md](todo_place_search.md).
- **VER-1 — git-derived versioning, sidebar build display, build-pair handshake
  check.** Completed 2026-08-28 (PR #89). Version computed from git at build
  time via one generator script embedding identical constants into the C++
  server and Swift client; sidebar shows build identity under the advanced
  overlay; the pairing Handshake verifies both were built from the same commit.
- **FACE-8 — configurable purge cutoff (`media.face.mergePurgeCutoff`): merges
  filter misfits, live from Settings; FACE-8b "Clear All Faces" factory reset
  of the people layer.** Completed 2026-08-24.
- **FACE-7 — matching accuracy: same-name merge, multi-exemplar clusters, join
  margin, outlier review.** Completed 2026-08-24.
- **STAMP-1 — film-camera date-stamp treatment for the day date/time label
  (DSEG7 Classic Italic, amber halation glow, ghost segments).** Completed
  2026-08-24.
- **FACE-6 — face-stack popup: click-to-open, inline rename, lens search,
  pick-the-cover (`SetFaceClusterCover`, pinned covers survive elections and
  merges).** Completed 2026-08-24.
- **FACE-1..5 — local facial recognition + natural-language person search.**
  Completed 2026-08-23/24: Vision detection + AuraFace ONNX embedding,
  incremental centroid clustering, PEOPLE tab with naming/merge/hide, QP-2
  person/face_count query dimensions, cannot-links, person aliases. Video
  faces deferred to a future video-support program.
- **QP-1 — local LLM query structurer (llama.cpp + Qwen2.5-1.5B Q4, GBNF
  grammar-constrained; LLM proposes, deterministic code verifies; regex parser
  stays as fallback and hermetic test baseline).** Completed 2026-08-23
  (PRs #53–#56).
- **RAW-EXIF — RAW files get the full EXIF field set.** Completed 2026-08-23
  on `feature/raw_exif_fields`, live-verified against real DNGs. LibRaw now
  extracts make/model/lens, ISO, aperture, shutter, focal, GPS, orientation;
  `MediaBackfill::backfillRawExif` converges old rows. Follow-ups: PR #58
  fixed the never-executed sweep selectors; SF_DATALESS files skipped; dead
  MP-2 thumbnail backfill removed.
- **EXIF-7 — query intent: bound constraints intersect, bare facts union.**
  Completed 2026-08-23 via QP-1a (algebra + regex fallback parser) and
  QP-1b–e (LLM structurer); every §11 acceptance item golden-tested.
  Spec: [todo_exif_query_intent.md](todo_exif_query_intent.md).
- **EXIF-1..6 — comprehensive EXIF-searchable prompt queries.** Completed
  2026-08-19/20: camera/ISO/aperture/shutter/focal/flash/date constraints plus
  gazetteer-geocoded place names split from semantic text; pure-metadata
  queries skip CLIP; parser vocabulary externalized to
  `config/exif_search_keywords.json`.
- **THUMB-1 — render thumbnails at the source image's aspect ratio.**
  Completed 2026-08-16 (PR #46). Fixed-height / variable-width tiles driven by
  display geometry, clamped to 3:1 and letterboxed past the clamp;
  `render_revision` left as the seam for the future non-destructive edit
  pipeline.
- **Scrolled-off thumbnails kept their download slots — cancellation never
  reached the shared load.** Fixed 2026-08-17; see `troubleshooting_and_fixes.md`.
- **DF-4 — the finder's per-run orphan-edge purge held the write lock ~25 s
  every 5 s at 14.9M edges.** Fixed 2026-08-17; see `troubleshooting_and_fixes.md`
  ("DF-4: Write-Lock Storm From the Per-Run Orphan-Edge Purge").
- **FILT-1 — the low-resolution filter un-ignored every file it rejected.**
  Fixed 2026-08-16 in `e759a3d1`; see `troubleshooting_and_fixes.md`.
- **DISC-1 — replace the id watermark with per-file discovery state.**
  Fixed 2026-08-15; see [todo_discovery_watermark.md](todo_discovery_watermark.md).
