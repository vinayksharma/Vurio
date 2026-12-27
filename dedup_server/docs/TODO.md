# TODO

The project's task list. One line per task, newest first, each pointing at the
document that holds its detailed specification.

An AI agent picking up a task should read the linked design document end to end
before touching code — the line below is an index entry, not a specification.

Completed tasks move to Done as one-liners; their spec documents are deleted
(the full specifications remain available in git history).

---

## Open

- **PIPE-OPT-1 — a faster processing pipeline.** *Planned 2026-12-26;
  work is on the branch `processing-pipe-optimization`. Steps 1 and 2
  are built (2026-12-26, not yet run in the app); 3 to 7 are open.*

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
     (`PreviewResult.timings`) and the `PipelineBench` report. Not done:
     the export path, sending the stages to the app, logging them.*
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
  5. **A lighter cache.** Each saved step is a full float picture (about
     50 MB at preview size), copied in and out. Half-float storage, or
     saving every few steps, cuts memory traffic.
  6. **Render only what is seen.** While dragging, render smaller and
     refine on release, with the size adapted from the measured tick
     time; when zoomed in, render the visible region.
  7. **GPU.** Per-pixel tools and blurs on Metal, with an equivalent
     elsewhere. The largest gain and the largest job; done last, and
     only if the numbers after steps 2 to 6 still call for it. A
     discrete card pays to copy pixels to and from it, so this needs
     numbers from both floor machines.
- **AUDIT-1 — audit trail.** *First part built 2026-12-26, not yet run in
  the app.* A table `audit_events` (event, file, path before, a JSON
  detail, who asked, when) that is only ever added to; `AuditOps` writes
  it. Today it records each eject and each restore done through the
  selected-photo calls, with the client's address as the actor. Still to
  do: the category ejects (errored, ignored) and purge, other events
  (delete, export, edits, catalogue changes), a real device or user
  identity for the actor, and a place in the app to read the trail.
- **EJECT-FOLD-1 — old ejects fold into one tile a day.** *Built
  2026-12-26, not yet run in the app.* A photo ejected longer ago than
  the delay (Settings › Ejected Photos, a day by default, kept in the
  catalogue) is not shown on its own: VU shows one tile at the tail of
  the day's reel with the count, which restores them all, and the viewer
  leaves them out of its strip and shows a restore button with the count
  for the day of the photo in view. Nothing folds while a search is
  active. BINNED is unchanged.
- **EJECT-FOLD-2 — fold and unfold a day's ejects by hand.** *Planned
  2026-12-26, decisions taken by the owner, nothing built.* Follows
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
- **SEARCH-1 — improve AI search and search in general.**
  *Asked for 2026-12-25. Not scoped or designed, nothing built: what is
  wrong with search today, and what "better" means, is still to be said
  by the owner.*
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
  source-file copy, missing folder); not tried by the owner, and not on
  real photographs or RAW files.*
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
  break, vectors never edited, the API lock) are written down. Not done:
  the app shows the refusal as import's ordinary per-recipe message and
  does not yet use `features`; `kMinor` stays 0 until the first release.*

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
    - *Content facts: `content.faces` built (the face scan's count). Not
      built: has sky, has people, subject area. The detectors' masks are
      stretched to their own peak, so they cannot say "none"; needs the
      unstretched response, a threshold tried on real photographs, and
      computing only when a condition reads them.*
    - *Histogram facts, built: `scene.shadows`, `scene.contrast`,
      `scene.colourfulness` (highlight clipping was already there). Not
      built: a sharpness or blur estimate; it needs a decode of about
      2000 px, not the 512 px the signals use.*
    - *Place and time facts, not built: daylight or night needs UTC and
      the capture time has no time zone; indoor or outdoor needs a
      classifier (the stored CLIP embedding could serve).*
    - *The app's condition list shows the new values; a time inserts as
      `source.capture_time.getHours()`.*
  - *CAP-1b, the language:*
    - *Recipe parameters, built 2026-12-25 (uncommitted; spec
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
    - *Not built for parameters: a condition that reads one
      (`params.warmth > 0`), making or editing parameters in the app
      (they come from a pipeline file), setting knobs in the recipe
      browser before applying, and a mark on a step's slider that says it
      follows a knob.*
    - *Computed values: a parameter given as a CEL expression returning a
      number (deferred at SPEC-1 in favour of drivers; the driver editor
      cannot show an arbitrary expression).*
    - *Recipes calling recipes: a node that runs another recipe by name.*
    - *Choose-one branches: the first branch whose condition holds, beside
      today's "every branch that holds".*
  - *CAP-1c, masks: depth range, edges, hue/saturation/luminance combined
    in one source, a mask taken from another branch's result. LAYER-1 is
    the large version of this.*
  - *CAP-1d, tools:*
    - *Local tone: shadows/highlights, tone mapping, local contrast. The
      usual "if the scene is contrasty" branch has no proper tool today.*
    - *Lens: distortion, chromatic aberration, lens vignetting removal;
      naturally conditional on camera and lens.*
    - *Colour: 3D LUT (a recipe can carry a look the tools cannot express),
      colour-space conversion, split toning, selective colour.*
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
  Implemented 2026-12-20, not committed, not tried by the user: 1a CEL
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
  that does not validate. Not done: the other seven services (library,
  duplicates, catalogues, settings, pairing, config, media).*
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
  *Implemented 2026-12-20 on `feature/image_adjustments` (uncommitted when
  written). Left open: tried only on a synthetic photo, so the thresholds in
  `src/adjustments/auto_enhance.cpp` need tuning on real photographs, RAW
  files and chains that already have edits; the multi-photo path was not
  exercised. Not built: straighten/level (the server has no horizon
  detection; the crop tool's auto-straighten runs in the client).*
  No spec document; the design is the header of
  `include/adjustments/auto_enhance.hpp`.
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

- **STRIP-1 — film strips resize to fill the available width on window resize.**
  *Reported 2026-08-24; not yet designed.*
  The horizontal film strips (VU day strips and BINNED group cards) keep the
  width they were laid out with, so growing or shrinking the window leaves a
  ragged right-hand gap or clips the strip instead of reflowing. They should
  track the container's width and re-lay out the tiles to fill it whenever the
  window size changes.

- **OFFLINE-1 — disconnected media, the remaining parts: a volume watcher
  that pushes availability changes, and a relink prompt when a drive comes
  back at a new path.**
  *Started 2026-06-11. Built: per-location availability from the mount table
  (`MediaAvailability`), `is_available` on the group and day APIs, the
  etched "Locate" mask on unavailable tiles, `LocateMissingFile`, eject and
  restore skipping disconnected files (`skipped_unavailable`), remap
  carrying `ejected_files_history`. Not built: (1) the mount-table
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
  tone".*
- **CATCHUP-2 — hand-drawn masks.** Brush, linear gradient and radial
  gradient, with add, subtract and intersect. *Corrected 2026-12-26: the
  engine already has linear, radial and brush mask sources with add,
  subtract and intersect. What is open is how they compare in use with
  Lightroom's (drawing and editing them in the viewer); not checked.
  HEAL-1 needs the same surface to mark a spot.*
- **CATCHUP-3 — lens corrections.** Distortion, chromatic aberration,
  lens vignetting and defringe from lens profiles. *Same item as CAP-1d
  "lens"; the Lensfun database could supply the profiles.*
- **CATCHUP-4 — retouching.** Spot healing and clone, generative
  remove, red-eye. *HEAL-1 is the generative part.*
- **CATCHUP-5 — raw development controls.** Camera colour profiles
  (camera-matching looks), highlight reconstruction, raw-stage denoise
  and sharpening with masking.
- **CATCHUP-6 — colour management.** A wide working space, an ICC
  profile embedded on export (none today, see EXPORT-1), soft proofing,
  HDR display output.
- **CATCHUP-7 — looks.** 3D LUT (already in CAP-1's order) and a
  calibration panel.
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
