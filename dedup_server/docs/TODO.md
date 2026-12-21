# TODO

The project's task list. One line per task, newest first, each pointing at the
document that holds its detailed specification.

An AI agent picking up a task should read the linked design document end to end
before touching code — the line below is an index entry, not a specification.

Completed tasks move to Done as one-liners; their spec documents are deleted
(the full specifications remain available in git history).

---

## Open

- **SPEC-3 — the specification grows after release without breaking recipes.**
  *Discussed 2026-12-20. To be settled BEFORE the first release: cheap now,
  awkward once recipes are in circulation. Nothing is built.*
  - *New software reading old recipes is already safe: each tool's `params`
    carries its own version and the tool upgrades older ones on read;
    `spec/pipeline/v1` is never edited in a way that changes an answer; the
    API lock (`ApiSpecTest`) refuses removals and retyping; the older
    `vurio-recipes` format still imports.*
  - *The gap is old software reading new recipes. Today an unknown tool,
    mask source, blend or signal is refused with a bare error ("unknown tool
    'halation'"). Three additions:*
    1. *A `requires` list in the pipeline file: what it uses beyond the
       base, e.g. `"requires": ["tool.halation@1",
       "field.source.face_count"]`, so an older reader can say "this recipe
       needs Vurio 1.3 or later" instead of failing to parse.*
    2. *An `optional` flag on a node. An older reader drops an optional
       step it does not know and tells the user; an unknown required step
       still refuses the recipe. NOT DECIDED: the same recipe then looks
       different on an older build. The alternative is strict refusal with
       the clear message from (1), which needs only (1).*
    3. *A capabilities call: `DescribeTools` already lists tools and
       versions; add the environment's fields and the spec's minor version,
       so a client or an AI writing a recipe can target what a server
       supports.*
  - *Versioning rules to write into `docs/todo_pipeline_spec.md`:*
    - *Minor versions are additive: `vurio.pipeline.v1` gains fields, tools
      and functions as 1.1, 1.2…; every valid 1.0 file stays valid and
      gives the same result.*
    - *A new condition field is always optional and tested with `has()`,
      as ISO is today, so one recipe works on a photo or a server without
      the fact.*
    - *A tool's output never changes under the same parameter version: a
      visible change is a new version, with an upgrade that keeps the old
      look.*
    - *v2 only for a real break (something removed, a meaning changed); the
      reader keeps reading v1 indefinitely.*
    - *Conformance vectors grow with each minor version and old vectors are
      never edited: that is the proof old recipes still answer the same.*
  - *Suggested: do (1) and the versioning rules regardless; decide (2)
    separately.*

- **CAP-1 — more for a programmable recipe to decide on, branch through and
  do.**
  *Discussed 2026-12-20. Today: 24 tools, 11 mask sources, 18 blend modes;
  global tone, colour and finishing are covered. Listed by what each adds
  to programmability, in the suggested order: condition inputs, recipe
  parameters, local tone and lens tools, LUT. Every addition follows the
  SPEC-3 rules. Nothing is built.*
  - *CAP-1a, condition inputs (new facts, little image code; the most
    programmability for the work):*
    - *File facts: width, height, orientation, RAW or not, capture time,
      lens model (the open item of `docs/todo_pipeline_spec.md` §7).*
    - *Content facts: face count, has sky, has people, subject area. The
      detectors exist as mask sources but conditions cannot read them.*
    - *Histogram facts: shadow and highlight clipping, contrast spread,
      colourfulness, a sharpness or blur estimate.*
    - *Place and time facts: daylight or night from capture time and
      location, indoor or outdoor.*
  - *CAP-1b, the language:*
    - *Recipe parameters: a recipe exposes a few named knobs ("strength",
      "warmth") that its steps read, making it a function, not a fixed
      program.*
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
