# SPEC-1 — A published specification for the processing pipeline

Discussed 2026-12-18, built 2026-12-20 except the app's part. Status per part is in §6.

## 1. What this is for

A Vurio pipeline (today: a recipe) becomes a document with a published
specification, so that:

- a person or an AI can write one and know before running it that it is
  well formed;
- a person can read what an AI wrote, and the other way round;
- another instance, or a different program altogether, reads the same file
  and gives the same answers.

Most pipelines are expected to be written by an AI and checked by a person.

## 2. Decisions

| # | Decision | Taken |
|---|---|---|
| 1 | The pipeline stays JSON, shaped as a node graph (`nodes[]` + `edges[]`) | 2026-12-18 |
| 2 | Validation by JSON Schema generated from the tool definitions | 2026-12-18 |
| 3 | Conditions are CEL expressions; no language of our own | 2026-12-18 |
| 4 | A CEL environment specification is published with conformance cases | 2026-12-18 |
| 5 | The spec replaces the **recipe** format. A photo's saved edit, the render engine, caches and undo are unchanged: conditions are evaluated when a pipeline is applied to a photo, as drivers are | 2026-12-20 |
| 6 | CEL is evaluated by cel-cpp, Google's reference implementation | 2026-12-20 |
| 7 | Drivers stay as they are and become part of the spec; CEL is for yes/no conditions (`when`) | 2026-12-20 |

Raised and not decided: an authoring layer (CUE or Pkl compiled to JSON) for
templates and reuse.

## 3. The published files

`dedup_server/spec/pipeline/v1/`:

| File | What it is |
|---|---|
| `environment.yaml` | The CEL environment: the variables a condition may use. A standard CEL environment file; cel-go, cel-java and cel-cpp load it as it is |
| `environment.proto` | The types of those variables |
| `conformance.json` | Cases: a condition, the values it is given, the answer every implementation must give |
| `pipeline.schema.json` | JSON Schema of a pipeline file, generated from the tool definitions (§5b) |
| `rendering.md` | What a pipeline does to pixels (PIPE-COMPILE-1 §9): the working space, the transfer functions, the single clip, each colour tool's formula, the blend modes, how a lane is merged, what is resampled and how |
| `render_conformance.json` | Render vectors: a 16×16 linear picture, a pipeline, the picture it must leave. 79 of them; an engine conforms within 1/1024 of the encoded range. Written and checked by `RenderConformance.*` (`VURIO_UPDATE_SPEC=1` rewrites it) |
| `examples/adaptive_develop.vurio-pipeline.json` | A worked example: 21 nodes, two forks of two branches each, 10 conditions, 10 driven values. `PipelineTest.TheAdaptiveDevelopExampleImportsAndAdaptsToThePhoto` imports it and checks what it decides for a night street, a daylight portrait and a scan |

A version folder is never edited in a way that changes an answer; a change
of that kind is `v2`.

## 4. Conditions (SPEC-1a, implemented)

A condition is a CEL expression that returns a bool.

### 4.1 Environment `vurio.pipeline.v1`

| Variable | Fields |
|---|---|
| `source` | `iso`, `shutter_seconds`, `aperture`, `focal_length_mm` (numbers); `camera_make`, `camera_model`, `lens_model` (text). All may be absent |
| `scene` | `brightness`, `light_colour`, `noise`, `highlights`: each 0..1, measured from the picture before any edit (LOOK-4) |

Added by CAP-1a (2026-12-22), all optional:

| Value | What it is |
|---|---|
| `source.width`, `source.height` | Pixels, as the picture is shown (upright). Absent when the library has no size for the file |
| `source.orientation` | `"landscape"`, `"portrait"` or `"square"`, from the two above |
| `source.is_raw` | A camera RAW file |
| `source.capture_time` | A CEL timestamp: the camera's clock, given as if it were UTC because the camera records no time zone. `source.capture_time.getHours()` is the hour the clock showed; `getMonth()` (0 = January), `getFullYear()`, `getDayOfWeek()` and comparison with `timestamp('2020-01-01T00:00:00Z')` work as in any CEL |
| `scene.shadows` | 0..1: the share of pixels with every channel ≤ 5, over 5 % (the mirror of `highlights`) |
| `scene.contrast` | 0..1: the 95th minus the 5th percentile of 8-bit luma, over 255 |
| `scene.colourfulness` | 0..1: Hasler and Süsstrunk's measure over 100 |
| `content.faces` | How many faces the library's face scan found. Absent until the file has been scanned; 0 is a real answer |

`content` is a third variable: what is in the picture. The formulas are
in `include/adjustments/scene_signals.hpp`. The three new `scene` values
are not driver signals. On 133 photographs drawn at random from the
development library: contrast 0.35 to 0.91 (5th to 95th percentile,
median 0.70), colourfulness 0.15 to 0.81 (median 0.40), shadows above
zero on a third.

Added by CAP-1a's second part (2026-12-27), all optional, and **measured
only when a condition reads them** (below):

| Value | What it is |
|---|---|
| `scene.sharpness` | 0..1: how sharp the sharpest part of the picture is. 1 = edges a pixel wide or less, 0 = four pixels or more, counted at 2048 px on the long side. Above about 0.7 the picture is sharp, under 0.5 soft. Absent for a picture with no edges to measure (a black frame) |
| `content.sky` | 0..1: the share of the picture that is sky. 0 = looked for, none. `content.sky > 0.02` reads as "has sky" |
| `content.people` | 0..1: the share that is people. `content.people > 0.02` reads as "has people" |
| `content.subject` | 0..1: the share the subject covers (what stands out from its background). 0 = no subject found |

*Sharpness* (`include/adjustments/picture_facts.hpp` has the formula in
full). The luma at 2048 px is smoothed at two scales (σ 0.8 and σ 3) and
the gradient taken of each. Where the coarse gradient is strongest (the
top 1 % of each of 8 tiles along the long side: edges, not noise) the
ratio of the two gradients gives the width of the blur that would turn a
step into that edge. The picture's width is that of its sharpest tenth of
tiles: what is in focus counts, not how much of the picture is. Sharpness
is `(4 − width)/3`, clamped. Measured: an ideal step reads as 0.9 to 1.0
px (the measuring adds about a pixel), a step blurred by σ as √(σ² + 1).
Three trial photographs blurred by σ 1, 2, 3, 4 (at 2048 px) read about
0.87, 0.60, 0.31, 0.02. Noise of σ 5 levels moved the width by 0.005 px
on the test picture and by at most 0.2 px on 40 photographs (a prototype
of the same measure).
The 113 trial photographs with edges read 0.65 to 1.00, median 0.94
(they are finished exports: all sharp). A picture smaller than 2048 px is
measured in its own pixels and counted as if enlarged to 2048, so a small
picture is less sharp than a large one of the same pixel-level detail.

*Sky and people* are the prompt model's answer (CLIPSeg) to "the sky"
and "a person" on a 512 px copy: the model's own response, not the mask
(a mask is stretched to its peak and cannot say "none"). A pixel counts
when the response is at or above 0.5 (sky) or 0.3 (people). *Subject* is
the platform's subject detector alone (Vision on macOS); the prompt
model's fallback used for the subject mask always answers with something,
so without a platform detector `content.subject` is absent. Each is
absent when its model is not installed.

Tried on 2026-12-27 on copies of the 120 exports photographs (119 JPEG,
one RAW) in a trial catalogue, the values read through `CheckCondition`
and laid out as contact sheets in order of each value:

- Sky at 0.5: 85 photographs read exactly 0 and none of them shows open
  sky; 26 read 0.02 or more, each with visible sky (a
  giraffe against the sky 0.48, the RAW with half its frame sky 0.49).
  At 0.3 a nearly black frame read as 0.71 sky; at 0.7 open sky was
  missed (the giraffe: 0.002).
- People: the people mask's model (a selfie segmenter) is not used. It
  marks whatever stands in front, a person or not: a cow read 0.61, a
  hyena 0.56. "a person" at 0.3: 13 photographs above zero, all 13 with a
  person in them (one is a hand alone), no animal. At 0.5 the same but
  the hand, and smaller areas (a portrait 0.09 against 0.31); at 0.7 only
  3. The area still reads low: three people filling about 40 % of the RAW
  read 0.35.
- Subject: 18 photographs read 0 (black frames, open water, enclosures
  with nothing in them), the rest follow the animal's or person's size
  (0.01 for a far bird to 0.62 for a cow's head).

*Measured on demand.* These cost a decode of 2048 px or a model run each
(0.3 s per photograph for all four on the development Mac), so a
photograph's values no longer carry them: the pipeline's conditions are
read first (`PipelineRequirements::fieldsRead`) and only the values they
name are measured, once per photograph, and remembered while the server
runs (`FactService`). `CheckCondition`, which lists every value for the
editor, measures all four. As with the signals, nothing measured on a
RAW's stand-in preview is kept.

Added by CAP-1b (2026-12-27): `params`, a map from a recipe parameter's
id to the number its knob stands at (§5d). `params.warmth > 0` reads one;
`has(params.tone)` or `'tone' in params` asks whether it is there. It is
a CEL map (`map(string, double)`), not a message: the ids are the
recipe's, so the environment cannot list them. What an id must be is
checked against the recipe, not by CEL (§5d).

`layers` and `group` (LAYER-1, LAYER-2) are not in v1: nothing computes
them yet.

Rules every implementation follows:

1. CEL standard library only. No extensions, no custom functions in v1.
2. A condition that does not parse, uses an undeclared variable or field,
   mixes types, or does not return a bool is **rejected when the pipeline
   is loaded**, with the position in the expression.
3. An absent field reads as its zero value (0, empty text). `has(source.iso)`
   tests for it.
4. A number may be ordered (`<`, `<=`, `>`, `>=`) against a literal of the
   other numeric kind: `source.iso >= 3200` is valid. Equality is not
   relaxed: `source.iso == 3200.0`. (cel-cpp: `enable_cross_numeric_comparisons`;
   cel-go: `cel.CrossTypeNumericComparisons(true)`.)
5. A condition that fails while running (division by zero) has no answer;
   the pipeline reports the error and treats the condition as false.

### 4.2 Conformance cases

`conformance.json` holds 63 cases (26 from SPEC-1, 16 added with CAP-1a, 9 with CAP-1b for `params`, 12 with CAP-1a's second part) as `{name, when, bindings, expect}`,
where `expect` is `true`, `false`, or `"rejected"`. The server's unit test
`ConditionTest.EveryConformanceCaseGivesThePublishedAnswer` runs them. An
implementation in another stack runs the same file.

### 4.3 In the server

- `ConditionEngine` (`include/adjustments/condition.hpp`): `check(expression)`
  and `evaluate(expression, bindings)`. It loads the same `environment.yaml`
  that is published (compiled into the binary), in strict mode.
- cel-cpp has no CMake build. `cmake/cel.cmake` is one: sources fetched at a
  pinned commit, 183 of its files compiled, the ANTLR-generated parser
  committed under `third_party/cel/`. New Homebrew dependency:
  `antlr4-cpp-runtime`. `third_party/cel/README.md` says how to move the pin.
- Cost: about 30 s more on a clean build (10 cores).

## 5. The pipeline file (SPEC-1b, implemented)

Format `vurio-pipeline` version 1 is what the app exports, what it
imports, and what the starter recipes in `assets/recipes/` are written in.
Files in the format before it (`vurio-recipes`, a nested chain per recipe)
still import.

```json
{
  "format": "vurio-pipeline",
  "version": 1,
  "environment": "vurio.pipeline.v1",
  "pipelines": [
    {
      "name": "Night halation",
      "description": "Red glow around lights, only when there are bright lights.",
      "nodes": [
        {"id": "denoise", "tool": "denoise", "params": {"version": 1, "luminance": 0.2, "color": 0.4},
         "when": "scene.noise > 0.5"},
        {"id": "key",  "tool": "luma_key", "params": {"version": 1, "keep": "highlights", "threshold": 0.95}},
        {"id": "glow", "tool": "blur", "params": {"version": 1, "radius": 0.008, "linear": true}},
        {"id": "halation", "name": "Halation", "merge": {"blend": "linear_add", "strength": 0.8},
         "mask": {"components": [{"source": "luminance", "params": {"lo": 0.0, "hi": 0.35}}]},
         "when": "scene.highlights > 0.05"},
        {"id": "grain", "tool": "grain", "params": {"version": 1, "amount": 0.25},
         "drivers": {"amount": {"signal": "scene_brightness", "points": [[0.25, 0.4], [0.75, 0.18]]}}}
      ],
      "edges": [
        {"from": "in", "to": "denoise"},
        {"from": "denoise", "to": "key"},
        {"from": "key", "to": "glow"},
        {"from": "glow", "to": "halation", "port": "layer"},
        {"from": "denoise", "to": "halation"},
        {"from": "halation", "to": "grain"},
        {"from": "grain", "to": "out"}
      ]
    }
  ]
}
```

- **Tool node**: one input, one output. `tool`, `params`, and optionally
  `blend`, `strength`, `enabled`, `drivers`, `when`.
- **Merge node**: two inputs, the default one (the base) and `layer`, with
  `merge` (blend, strength), `mask`, and optionally `name`, `enabled`,
  `drivers`, `when`. A branch is the line of steps from the node it forks at
  to a merge's `layer` port.
- `in` and `out` are the picture coming in and going out.
- **Ids** only say what connects to what. On import every step gets an id
  of its own, so a file may use readable ones (`denoise`, `halation`).
- **`when`** false for a photo: a tool node is switched off; a merge node
  is switched off, which skips its whole branch.

### 5.1 What the engine can run

The graph form can describe more than the engine renders (§3.3 of
`todo_tool_chain.md`: lanes fork from one image and merge back in order).
`PipelineGraph::toChain` accepts a pipeline only if:

1. every node has a unique id and is a tool node or a merge node; every
   edge joins known nodes; every input has exactly one edge; one edge
   reaches `out`; every node leads to `out`; there is no cycle;
2. a step's picture goes on to one step, or forks into branches that are
   merged back: no node is used in two places;
3. a merge's branch forks from the step its base comes from (through any
   merges of the same fork before it): a branch cannot read the picture
   after another step, or from another branch.

Anything else is refused with the node id and the reason. The chain
validation that already existed then applies: tool limits, no geometry in
a branch, nesting at most 3 deep.

Under these rules a pipeline converts to the chain the engine and the
database use (a fork and its merges ⇄ a split node with lanes) and back
without loss. One difference: a split has an on/off switch of its own and
the graph has no split, so a switched-off split is written as each of its
merges switched off.

### 5.2 Applying a pipeline to a photo

Unchanged from recipes except for `when`: the server answers each
condition once for the photo, then resolves drivers. A step or branch
whose answer is no is added **switched off**, with its condition kept. The
saved edit holds plain values, as today, and its render revision does not
depend on `when`.

Where the values come from: `scene` and the exposure in `source` from the
scene signals (LOOK-4); focal length, camera make and model, and lens from
the library's EXIF columns.

A recipe's identity (its content hash) includes its conditions, as it
includes its drivers. The four starters hash as they did in the old format,
so an existing library sees no change.

## 5b. The schema (SPEC-1c, implemented)

`spec/pipeline/v1/pipeline.schema.json` (JSON Schema 2020-12) is generated
by `PipelineSchema::generate()` from the tool registry, the mask sources,
the blend modes and the signal list: every tool, every parameter with its
type, limits and default, which parameters a driver may follow. The unit
test `PipelineTest.TheCommittedSchemaIsWhatTheRegistryGenerates` fails when
the committed file and the registry differ; run it once with
`VURIO_UPDATE_SPEC=1` to rewrite the file after changing a tool.

- The schema refuses a parameter the tool does not have, and so does
  import (`RecipeStore::fileEntries`), naming the step and the parameter:
  the engine would ignore it, so a misspelt name would import and do
  nothing. Import checks `params` written for the tool's current version
  (and a mask source's likewise); an older version is left to the tool's
  migration, where the schema is still the stricter of the two. A saved
  edit is not checked this way: one written by a newer build keeps the
  keys this build does not know.
- The schema also defines the two shapes the API carries as JSON text
  (SPEC-2, `spec/api/v1`): `$defs/chain`, the nested form with split
  nodes and their branches, and `$defs/document`, a photograph's saved
  edit. They use the same tool definitions as the file. A step's `id` is
  required in a pipeline file, where edges name it, and optional in a
  chain, where the server gives one.
- `ApiSpecTest.WhatTheServerWritesConformsToTheSchemas` validates the
  starters, the example, and the chain and document made from each, with
  a small validator in the tests (`tests/unit/mini_json_schema.hpp`).
- The wiring rules (§5.1) and the conditions cannot be expressed in JSON
  Schema. The server checks those on import.
- Checked once by hand with a validator (Python `jsonschema`): the four
  starters pass; a misspelt tool, a misspelt or out-of-range parameter, an
  unknown blend, signal, mask source or port are each refused. The server
  itself has no schema validator.

## 5c. Growing after release (SPEC-3, implemented)

The specification will gain tools, mask sources, blend modes, signals and
condition values after the software is released. Two things must hold:
a recipe written today keeps working, and a recipe written tomorrow is
handled honestly by a build from today.

**What a pipeline needs.** A requirement is a short name:

| Name | Meaning |
|---|---|
| `tool.<id>@<n>` | the tool, with `params` of version n |
| `mask.<id>@<n>` | the mask source, likewise |
| `blend.<mode>` | the blend mode |
| `signal.<id>` | the scene signal a driven value follows |
| `field.<path>` | the value a condition reads: `field.source.iso` |
| `spec.parameters` | the pipeline has parameters that its values follow (§5d) |
| `spec.parameters.conditions` | a condition reads a parameter, `params.<id>` (§5d) |
| `spec.choose` | a fork chooses one of its branches (§5e) |
| `tool.recipe@1` | a step runs another recipe (§5f). Named as a tool, so a build from before it refuses the recipe as it refuses any tool it lacks |

A build has a tool or a mask source at every version up to its own.

- A pipeline may carry `"requires": [...]`. Export writes it, complete and
  sorted. A hand-written file may leave it out. It may also name something
  not in the table (a future kind): a reader that does not know a name
  does not have it.
- The file may carry `"minor": n`: it was written for specification
  1.n. It is informative; `requires` is what a reader checks.
- **Import refuses** a recipe that needs something the build does not
  have, and says what (decided 2026-12-21: refuse, do not skip; a recipe
  looks the same wherever it runs). The reader checks the listed needs
  first, before converting the graph, then what the content itself uses,
  so a file without the list gets the same answer. The message reads
  "this recipe needs a newer version of Vurio: it uses the tool
  'halation' and version 2 of the Grain tool (this version has 1), which
  this version does not have". Before this, an unknown tool was imported
  and did nothing.
- A photograph's saved edit is not held to this: a sidecar written by a
  newer build keeps its unknown steps untouched, as before.
- `DescribeTools` returns what the server has (`features`), the
  environment's name and the minor version, so a client, or an AI writing
  a recipe, can target a given server.

**The rules for changing the specification** (`PipelineRequirements::kMinor`
is the current minor version):

1. A minor version only adds. Every file valid under 1.n is valid under
   1.n+1 and gives the same result. Adding a tool, mask source, blend
   mode, signal, condition value or file key raises the minor version once
   the software is released.
2. A new condition value is always optional (`optional` in
   `environment.proto`) and tested with `has()`, as `source.iso` is, so
   one recipe works on a photograph or a server without it.
3. A tool's output never changes under the same `params` version. A
   visible change is a new version of its parameters, and the tool
   upgrades the old version to settings that keep the old look.
4. Nothing published is removed or given another meaning. That would be
   version 2: a new folder (`spec/pipeline/v2`), a new environment name,
   and the reader keeps reading version 1, as it still reads the older
   `vurio-recipes` format.
5. Conformance vectors are added with each minor version; an existing
   vector is never edited. They are the proof that old conditions still
   answer the same.
6. The API follows the same rule and a test enforces it
   (`spec/api/v1/api.lock.json`): calls and fields are added, never
   removed, renumbered or retyped.

## 5d. Recipe parameters (CAP-1b, first part, implemented)

A recipe may expose a few named knobs. A knob does nothing by itself: a
step's value follows it through a driver, the same construct that
follows a scene signal. So "Warmth" can move a temperature one way and a
tint another, each along its own curve.

**In a pipeline file** the pipeline lists its parameters once, and a
driver names one:

```json
"parameters": [
  {"id": "warmth", "label": "Warmth", "min": -1, "max": 1, "default": 0.25,
   "description": "Cooler to the left, warmer to the right."}
],
"nodes": [
  {"id": "balance", "tool": "white_balance", "params": {"version": 2, "temperature": 0.075},
   "drivers": {"temperature": {"param": "warmth", "points": [[-1, -0.3], [0, 0], [1, 0.3]]}}}
]
```

- `id`: lower-case letters, digits and `_`, starting with a letter, at
  most 32 characters. `min` below `max`, `default` within them. `label`
  and `description` are optional. At most 8 parameters.
- A driver follows a signal or a parameter, never both. Its points are
  `[parameter value, value]`, linear between and held outside, as for a
  signal.
- Import refuses a driver that names a parameter the pipeline does not
  declare, a declared parameter no driver follows, and one declared twice.
- A step may have values that follow parameters, values that follow
  signals and a condition, all at once.

**In a chain** (a stored recipe, a photograph's document) there is no
list. Each driver that follows a parameter carries the parameter's
`declaration` (label, min, max, default, description), and on a
photograph the `value` the knob stands at; without `value` it stands at
the default. Import writes the declarations in; export takes them out
again and writes the list. This keeps a chain whole wherever it goes
(copy and paste, a sidecar, a saved recipe) with no second place to keep
in step.

**Whose knob.** An applied recipe's top-level steps share a `group.id`;
a knob belongs to the steps of one group, so two applied recipes that
both have "strength" do not move each other. Steps in no group form one
scope of their own.

**What happens when.**

- *Apply* (`ApplyRecipe.parameters`, a map of id to value): the knobs are
  set, then every driver is resolved. A knob left out takes its default; a
  name the recipe does not have refuses the request.
- *Moving a knob afterwards* (`SetChainParameters`): the value is written
  into the drivers of that group that follow the knob, and the values they
  give are written into their steps. Nothing else changes, nothing is
  saved; the caller commits the chain as any other edit.
- *A value set by hand* stops following its knob (the app removes that
  driver), as a value set by hand stops following a signal.
- *Saving a photograph's chain as a recipe*: where each knob stood becomes
  its default.
- *Identity*: a recipe's content hash covers each parameter driver's id,
  limits, default and points; not the label, and not where a knob stands
  on a photograph. A recipe without parameters hashes as before.

`spec/pipeline/v1/examples/parametric_print.vurio-pipeline.json` is a
worked example: five knobs, one step that follows the photograph's noise,
one condition.

**The packaged recipes** (`assets/recipes`) have knobs too. At its
defaults each gives exactly the values it shipped with before (a test
holds this), so applying one looks as it always did.

| Recipe | Knobs (default) |
|---|---|
| Mono, red filter | Strength (1): colour picture to full black and white. Tone (0): warms the greys towards sepia. |
| Soft contrast | Contrast (0.5). Colour (0, from −1 to 1). |
| Warm vignette | Warmth (0.5). Vignette (0.5). |
| Cine Tungsten 800 | Halation (0.5): both glow branches. Tint (0.5): teal shadows and warm highlights. Grain (1): how much of the grain shows; its amount still follows the scene. Vignette (0.3). |

A library whose packaged recipe was never edited takes the new version
at the next start, as for any change to a packaged recipe; an edited one
is left alone. Photographs a recipe was applied to before keep their
chain as it is, without knobs.

**A condition that reads a knob** (2026-12-27). A step or a branch may
act only where a knob stands somewhere: `"when": "params.grain > 0"`, or
with the photograph, `"when": "params.clean >= 0.5 && source.iso >= 1600"`.

- `params.<id>` is the knob's value, a number. The scope is the same as
  for a driver: the knobs of the recipe the step belongs to.
- A recipe is refused (import, save, update) when a condition reads
  `params.<id>` and the recipe has no parameter of that id. The message
  names the step and the parameter. `params['x']` and `'x' in params` are
  not checked this way; a missing key read with `[]` fails while running
  and counts as no (§4.1 rule 5).
- *Apply*: the knobs are set first, then the conditions are answered, so
  a condition sees the values the recipe is applied with.
- *Moving a knob* (`SetChainParameters`): the conditions of that recipe
  that read a parameter are answered again, on as well as off; the reply
  says how many steps changed (`conditions_changed`). A condition that
  reads no parameter is left as it stands, because the knob cannot have
  changed its answer and the user may have switched its step by hand.
  With `file_path` the photograph's values are bound too; without it a
  condition that also reads the photograph is left alone.
- A step switched by hand whose condition reads a knob goes back to the
  condition's answer when a knob of its recipe is next moved.
- `CheckCondition.parameters` gives the knobs to check and answer a
  condition against; a `params.<id>` not among them is refused.
- A recipe with such a condition requires `spec.parameters.conditions`,
  so a build from before refuses it by name rather than failing on an
  unknown variable.
- Identity: the condition text is already in the recipe's hash.

Not built: making or editing parameters in the app (they come from a
pipeline file), and the knobs on the recipe browser before applying.

## 5e. Choose-one branches (CAP-1b, implemented 2026-12-27)

Without anything said, every branch of a fork whose condition holds is
applied. A merge node (in a chain: a branch of a split) may carry
`"choose": "first"`:

```json
{"id": "night", "merge": {"blend": "normal"}, "when": "scene.brightness < 0.25", "choose": "first"},
{"id": "noisy", "merge": {"blend": "normal"}, "when": "scene.noise > 0.5",       "choose": "first"},
{"id": "plain", "merge": {"blend": "normal"},                                     "choose": "first"}
```

- Among the merges of one fork that carry it, taken in merge order, only
  the first whose condition holds is applied. The others are switched
  off, as a `when` that answers no switches off.
- One with no `when` always holds. Placed last it is the "otherwise";
  placed earlier, nothing after it is ever chosen.
- A merge of the same fork without the key is not part of the choice: it
  goes by its own condition alone, as before.
- A condition that fails while running does not hold (§4.1 rule 5).
- The choice is made from the conditions, not from what is switched on:
  a chosen branch the recipe has switched off stays off and still takes
  the choice.
- It is answered wherever `when` is: on apply, when a chain is carried to
  another photograph, and when a knob is moved if any condition among
  the choosing branches reads a parameter (then all of them are answered
  again together).
- `"first"` is the only value. On a tool node the key is refused.
- The key is on each merge because the file has no node for the fork.
- Identity: part of the recipe's hash. A recipe without the key hashes
  as before.
- A recipe that uses it requires `spec.choose`.

Not built: the app shows such branches switched on and off as the
answer falls, but has no control to make a branch a choosing one.

## 5f. A recipe runs another recipe (CAP-1b, implemented 2026-12-27)

A step may run another recipe by name. It is written as a tool node
whose tool is `recipe`:

```json
{"id": "base", "tool": "recipe",
 "params": {"version": 1, "name": "Soft base", "values": {"strength": 0.8}},
 "when": "content.faces > 0"}
```

- `name` is the called recipe's name in the reader's library. `values`
  (optional) puts the called recipe's parameters where the caller wants
  them; one left out stands at its default.
- The node may carry `enabled` and `when`. It cannot carry a blend, a
  strength or driven values.
- It may stand anywhere a tool node may, a branch included.

**It is expanded when the calling recipe is applied.** A photograph's
chain never holds a call; it holds the called recipe's steps in the
call's place, under the calling recipe's group, so the application is
one row in the app and one thing to remove. In order:

1. The called recipe is looked up by name. Not found: the apply is
   refused, "the recipe 'A' runs the recipe 'B', which is not in the
   library". Nothing is applied in part.
2. Its geometry steps (crop, rotate) are left out: a call adds a look,
   not a crop.
3. Its own calls are expanded first, by the same rules. A recipe that
   reaches itself is refused. At most 4 recipes deep, at most 32 calls
   in one application.
4. Its parameters are set (`values`, else defaults) and the values that
   follow them are written. A name in `values` the called recipe does
   not have refuses the apply.
5. **The called recipe's knobs end at the call.** The photograph shows
   the calling recipe's knobs only. So the drivers that followed them
   are removed (the values stay), and a condition that read one, or a
   fork that chose by one, is answered now and removed: a no leaves the
   step switched off.
6. The call's `when` is carried by each step it became:
   `(call's condition) && (step's condition)`, or the call's alone. For
   a split, by each of its branches. So a conditional call is answered,
   and answered again on another photograph, like any condition. A call
   that is switched off puts its steps in switched off.
7. The steps then go through the calling recipe's ordinary apply:
   conditions, driven values, validation (a called recipe's steps inside
   a branch must be allowed in a branch).

**In a recipe** the call is kept as written. Save and import check its
shape and that a recipe does not name itself; whether the named recipe
exists is checked only on apply, because a file may arrive before the
recipe it calls and a library changes. A call is by name: renaming or
deleting the called recipe breaks the caller, with the message above.
The call's name and values are part of the caller's hash; what the
called recipe contains is not.

`examples/choose_and_call.vurio-pipeline.json` holds two recipes: one
runs the other, chooses one of three branches by the scene's
brightness, and adds a vignette when its knob is past the middle.

Not built: a caller's knob driving a called recipe's parameter; the
called recipe's knobs staying live on the photograph; a way in the app
to add a call (it comes from a pipeline file) or to see, in the recipe
browser, that a recipe runs another.

## 5g. The tables of LUT steps (CATCHUP-7, implemented 2026-12-27)

The `lut` tool reads a 3D colour table from a `.cube` file
(`rendering.md` §3 has the lookup). A table is large (a 33-point one is about
36,000 entries), so a step does not hold it: `params.lut` names it, and
the file carries it once:

```json
{
  "format": "vurio-pipeline", "version": 1,
  "luts": {
    "warm": {"name": "Warm fade", "cube": "LUT_3D_SIZE 33\n0 0 0\n0.031 0 0\n…"}
  },
  "pipelines": [
    {"name": "Faded",
     "nodes": [{"id": "look", "tool": "lut", "params": {"version": 1, "lut": "warm"}, "strength": 0.8}],
     "edges": [{"from": "in", "to": "look"}, {"from": "look", "to": "out"}]}
  ]
}
```

- `luts` is a file key (SPEC-3 rule 1: added, optional). Each entry has
  `cube`, the text of a 3D `.cube` file, and optionally `name`.
- The key is whatever the file's steps use. On import the server keeps a
  table under an id of its own (the SHA-256 of its size, domain and
  entries as 32-bit floats, 64 hexadecimal characters) and gives the
  steps that id. Export writes the tables under those ids, with nine
  significant digits per number, which a 32-bit float survives exactly:
  a file exported and imported again names the same tables.
- A recipe is **refused** on import when a step names a table that is
  neither in the file nor in the library already, or when the table's
  text cannot be read; the message says which and why ("its LUT 'Warm
  fade' cannot be read: line 4: an entry is not three numbers").
- The requirement is `tool.lut@1`, as for any tool: a build from before
  the tool refuses the recipe.
- Read from a `.cube` file: `#` comments, `TITLE`, `LUT_3D_SIZE` 2 to
  65, `DOMAIN_MIN`, `DOMAIN_MAX`, `LUT_3D_INPUT_RANGE`, the entries. Not
  read: a 1D table, a size above 65.
- The tables are kept with the recipes (they belong to the app, not to
  one catalogue): `ListLuts`, `AddLut`, `RemoveLut` (spec/api/v1). A
  photograph's saved edit names a table by its id too; when the table
  has been removed, or the photograph is opened where it never was, the
  step changes nothing and the rest of the edit is as it was.
- How much of the look shows is the step's `strength`, as for any tool.

## 6. Parts

| Part | What | Status |
|---|---|---|
| SPEC-1a | CEL engine in the server, environment v1, conformance cases | Implemented 2026-12-20 |
| SPEC-1b | Pipeline file format, its wiring rules, conversion to and from the chain; export, import and starters use it | Implemented 2026-12-20 |
| SPEC-1c | `pipeline.schema.json` generated from the tool registry, committed, with a test that fails when the two drift | Implemented 2026-12-20 |
| SPEC-1d | `when` end to end in the server: checked on save and import, answered on apply | Implemented 2026-12-20 |
| SPEC-1e | App: a step's or branch's condition shown, added, edited and removed in the inspector; exports named `.vurio-pipeline.json` | Implemented 2026-12-20 |

### 6.1 The app (SPEC-1e)

- **Inspector.** A step has an "Only if" row; a branch has the same field
  under its "When" control (below). "Add
  condition" opens a text field; Return checks the text with the server
  and saves it only if it checks, otherwise the checker's message is shown
  under the field and nothing is saved. A list button inserts one of the
  values a condition can read, each shown with the open photo's value.
- **Answer.** Under the field: true or false for the open photo. Saving a
  condition switches the step on or off to match its answer, as applying a
  recipe would. When the two later disagree (the eye was pressed), the row
  says so and offers "Switch on" / "Switch off".
- **Chain list.** A step or branch with a condition carries an "IF" mark;
  its tooltip is the condition.
- **A split has no condition**: in the file a split does not exist, only
  its branches' merges do.
- **Removing a condition** switches the step or branch back on when the
  condition is what had it off (it is off and the answer for the open
  photo is no). One muted by hand, or off with no answer, stays as it is.
- **A branch has one control, "When".** Its modes are Always, In dark
  scenes, In bright scenes, Custom (the strength follows a scene signal,
  LOOK-6) and "If a condition holds" (SPEC-1's `when`). Picking the
  condition mode drops the strength driver; leaving it drops the condition
  in the same history step. A branch that arrives from a file with both
  shows the strength mode and the condition field under it. "When" sits
  outside the branch's other controls, which are disabled while it is off.
- **Knobs (CAP-1b, 2026-12-27, not run on the screen).** A slider whose
  value follows a recipe knob shows a dial mark in place of the link
  mark; its tooltip names the knob and its menu has "Stop following".
  The condition field's list holds the knobs of the step's recipe as
  `params.<id>` with their values, the check is made against them, and
  the answer under the field is asked again when a knob moves. Moving a
  knob sends the photograph, so a condition that reads a knob and the
  photograph is answered too; the steps it switches come back in the
  same reply as the values.
- **Import result (SPEC-3, 2026-12-27, not run on the screen).** Each
  file is named. A recipe that was not imported shows its reason in
  full under its name. One whose `requires` holds something the
  server's `features` lack is marked "newer" and counted in a line
  "N recipes need a newer version of Vurio"; a file whose `minor` is
  above the server's says which specification it was written for.
- **Carried to another photo.** Pasting a chain or a tool, and the test
  strip, send the chain through `ResolveDrivers`, which now also answers
  its conditions for the photo it lands on (`Conditions::answer`): each
  step and branch with a condition is switched on or off by the answer,
  both ways, since the on/off it arrives with belongs to the photo it was
  copied from. A step without a condition keeps its mute. A condition with
  no answer leaves its step as copied and the app says so. Pasting a
  tool's settings onto a tool of the same kind takes the on/off too when
  the copied tool has a condition.
- **Server.** `CheckCondition(expression, file_path)` checks, answers for
  the photo, and lists `ConditionEngine::fields()` with the photo's values.

## 7. Open

- CAP-1a, the condition values not built yet, each with what stops it
  (both wait for the owner, `docs/TODO.md` "Needs the owner"):
  - Daylight or night from capture time and location. The capture time is
    the camera's clock with no time zone, and the sun's height needs UTC.
    Meanwhile `scene.brightness` (the scene's exposure value) and
    `source.capture_time.getHours()` answer most of it.
  - Indoor or outdoor. Nothing classifies it today; the CLIP embedding
    the library already stores could, by comparison with two phrases,
    after a trial on real photographs.
- CAP-1a's second part (§4.1), what is left of it:
  - The thresholds come from 120 photographs of one kind (zoo, street,
    two portraits). Not tried: snow, sea and mist against the sky,
    statues and pictures of people, night.
  - `content.people` reads the area low and misses nobody in the trial,
    but a detector made for people (with a "none" answer) would give a
    truer area. None is installed.
  - A model that is missing when a value is first asked for leaves the
    value absent until the server restarts.
  - The editor's list measures all four values for the photograph it is
    opened on, read by the condition or not.
- `source.width` and `source.height` are absent for a file whose size the
  library did not record (about 5 % of the development library).
- An authoring layer (CUE or Pkl) for templates and reuse: raised, not
  decided.
