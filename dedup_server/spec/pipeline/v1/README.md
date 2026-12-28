# Writing a Vurio pipeline file

A pipeline file holds one or more recipes: named edits that Vurio applies
to a photograph. This page is for whoever writes one by hand or by
program, a person or an AI agent. With this folder alone you can write a
recipe that Vurio accepts and that does what was asked.

| File | What it is |
|---|---|
| `pipeline.schema.json` | The format, as JSON Schema. Every tool, mask, blend mode and signal is in it, each parameter with its range, its default and a description of what it does and which way it goes |
| `rendering.md` | What each step does to the pixels, as formulas |
| `environment.yaml`, `environment.proto` | What a condition (`when`) may read, as a CEL environment |
| `examples/` | Complete files that import as they are |
| `conformance.json`, `render_conformance.json` | Test vectors for someone building their own reader |
| `auto.md`, `auto_conformance.json` | What Auto measures in a photograph and the chain it writes for it, with vectors |

## How to work

1. Decide the steps. Read each candidate tool's description in the schema
   (`$defs/tool_<id>`): it says what the tool is for and when to choose it
   over a neighbour. Read each parameter's description for its unit and
   its direction. Do not guess a sign: positive `temperature` is warmer,
   positive `rotate.angle` is clockwise, a positive `hue.degrees` and a
   positive `hsl` band hue turn opposite ways. It is all written there.
2. Write the file (the shape is below). Start from an example.
3. Check it without storing anything: `RecipesService.ImportRecipes` with
   `check_only` true answers `valid` or the reason for each recipe. Every
   check an import makes is made.
4. Import it, apply it to a photograph, and look at the result (the API
   page, `../../api/v1/README.md`, has the calls).

## The shape

```json
{
  "format": "vurio-pipeline",
  "version": 1,
  "environment": "vurio.pipeline.v1",
  "pipelines": [
    {
      "name": "Warm and crisp",
      "description": "Warms the picture a little and sharpens it.",
      "nodes": [
        {"id": "warm", "tool": "white_balance", "params": {"version": 2, "temperature": 0.06}},
        {"id": "crisp", "tool": "sharpen", "params": {"version": 1, "amount": 0.4}}
      ],
      "edges": [
        {"from": "in", "to": "warm"},
        {"from": "warm", "to": "crisp"},
        {"from": "crisp", "to": "out"}
      ]
    }
  ]
}
```

- `in` is the photograph coming in, `out` the result. They are not nodes.
- A node's `id` only says what connects to what. Use readable ones; the
  server gives each step an id of its own on import.
- `params.version` is the version of that tool's parameters you wrote
  for: the `maximum` of `version` in the tool's schema. A parameter left
  out takes its default. A parameter the tool does not have is refused,
  so a misspelt name cannot pass silently.
- A tool step other than a geometry tool or a `recipe` step also takes
  `strength` (0 to 1: how much of the step shows). A tool whose schema
  entry lists `blend` (the layer tools: it makes a picture that is laid
  over the one coming in) takes a blend mode as well.
- `enabled: false` keeps a step in the recipe, switched off.

## Wiring

There are two kinds of node.

- A **tool node** has one input and one output.
- A **merge node** has two inputs: the default one is the picture, and
  the one named by `"port": "layer"` is a branch. It blends the branch
  onto the picture through a `mask`, with `merge.blend` and
  `merge.strength`. No mask components: everywhere.

A **branch** is the line of steps from the node where it forks to a
merge node's `layer` input. To change only part of a picture: fork, run
the steps on the branch, merge through a mask.

```json
"nodes": [
  {"id": "warm", "tool": "white_balance", "params": {"version": 2, "temperature": 0.06}},
  {"id": "deeper", "tool": "hsl", "params": {"version": 1, "blue_sat": 0.3, "blue_lum": -0.25}},
  {"id": "sky", "name": "Sky", "merge": {"blend": "normal", "strength": 0.6},
   "mask": {"components": [{"source": "sky", "params": {"version": 1}}]},
   "when": "content.sky > 0.02"},
  {"id": "crisp", "tool": "sharpen", "params": {"version": 1, "amount": 0.4}}
],
"edges": [
  {"from": "in", "to": "warm"},
  {"from": "warm", "to": "deeper"},
  {"from": "deeper", "to": "sky", "port": "layer"},
  {"from": "warm", "to": "sky"},
  {"from": "sky", "to": "crisp"},
  {"from": "crisp", "to": "out"}
]
```

Here `warm` forks: its picture goes on to `sky` as the base, and through
`deeper` to `sky` as the layer. The rules the server holds a file to:

1. Every node has a unique id and is a tool node or a merge node. Every
   edge joins known nodes (or `in`, `out`). Every input has exactly one
   edge. One edge reaches `out`. Every node leads to `out`. No cycles.
2. A step's picture goes on to one step, or forks into branches that are
   merged back. No node is used in two places.
3. A merge's branch forks either from the step its base comes from
   (through any merges of the same fork before it), or from the merge
   directly before it. The two mean different things:
   - Several branches forking from one step all read that step's picture;
     their merges follow one another, each taking the one before as its
     base. With blend `normal`, a later one covers an earlier one where
     their masks overlap.
   - A branch forking from a merge reads the picture that merge made, so
     its change is added on top of the earlier one. This is the usual way
     to make one masked change after another: `in` to `a` to merge `m1`
     (layer), `in` to `m1`; then `m1` to `b` to merge `m2` (layer), `m1`
     to `m2`.

   A branch cannot read the picture from anywhere else: not from a step
   further back, and not from inside another branch.
4. A branch may fork straight from `in`.
5. No geometry tool (`rotate`, `crop`, `perspective`, `lens`) in a branch.
   A branch may fork inside a branch, at most 3 deep; an inner branch
   changes only what its parent branch covers.
6. A straighten (`rotate.angle` other than 0) must be followed directly
   by a `crop` that lies inside the turned picture. Crop fractions are of
   the canvas the crop receives, origin top left.

A file that breaks a rule is refused with the node's id and the reason.

## Masks

A mask is a list of components, each a `source` with `params`, combined
in order by each component's `op` (`add`, `subtract`, `intersect`), then
optionally `invert` and `feather`. The sources are in the schema under
`$defs/mask`, each described: drawn shapes (`linear`, `radial`, `brush`),
ranges (`luminance`, `color_range`), and detectors that find something in
the picture (`sky`, `subject`, `people`, `skin`, `faces`, `prompt`).
A shape's positions and sizes are fractions of the picture, origin top
left; each parameter's description says of which side. To use one area
in two branches, write the same component in both: a mask cannot be
named and referred to.

A detector that is missing or finds nothing gives no coverage: the
branch changes nothing. Inverted, that mask covers the whole picture, so
put a condition on a branch whose mask is an inverted detector.

## Conditions

`when` on a tool node or a merge node is a CEL expression that returns a
bool. It is answered once for a photograph, when the recipe is applied.
False: a tool node is added switched off; a merge node is added switched
off, which skips its whole branch.

What it may read is in `environment.yaml` and `environment.proto`:
`source` (the file and what the camera recorded), `scene` (what the
picture measures as), `content` (what is in the picture: sky, people,
faces, subject), and `params` (the recipe's own parameters).

A value marked `optional` may be absent (a scan has no ISO; a picture
not yet looked at for sky). **An absent number reads as 0 and an absent
text as empty**, so `source.iso < 800` is true for a scan. Say what you
mean with `has()`: `has(source.iso) && source.iso >= 3200` for "known to
be high", `!has(source.iso) || source.iso < 800` for "low or unknown".
For what is in the picture, 0 and absent both mean "not found" for most
purposes: `content.sky > 0.02`, `content.people > 0`, `content.subject >
0.02` are the usual tests.

Beyond the shares, a condition may read how a region looks and what
kind of scene it is: `scene.haze`, `scene.range`, `scene.tilt`,
`content.sky_brightness`, `content.sky_highlights`,
`content.ground_brightness`, `content.subject_brightness`,
`content.skin`, `content.skin_brightness`, and the kinds
`scene.sunset`, `scene.night`, `scene.fog`, `scene.snow`,
`scene.indoor` (true or false; absent reads as false). These are the
readings Auto takes; `auto.md` says how each is measured. For example
`scene.haze > 0.35 && !scene.fog`, or
`content.sky_brightness > 0.78 && content.sky_highlights < 0.25`.

`RecipesService.CheckCondition` parses an expression and, given a
photograph, returns what it evaluates to and every value it read.

Among branches of one fork that carry `"choose": "first"`, only the first
whose condition holds is applied; one with no condition always holds.
That is an if, else-if, else.

## Parameters: knobs a recipe exposes

A recipe may expose up to 8 named knobs. A knob does nothing by itself:
a step's value **follows** it through a driver.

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

A driver may also follow a **scene signal** (`"signal": "iso"`), so a
value adapts to each photograph. The signals are listed and described in
the schema under `$defs/driver`.

- A driver sits under a node's `drivers`, keyed by the parameter it drives (or `strength`). Before rendering it replaces that parameter's stored value with the value it gives for the photograph.
- Points are [signal or parameter value, resulting value], 1 to 8 of them, with strictly increasing first numbers. Between two points the result is interpolated linearly.
- Below the first point the result is the first point's value and above the last point it is the last point's value: the ends are held, not extrapolated. A single point is a constant.
- When the photograph has no reading for the signal, the driver does nothing and the parameter keeps the value stored in the node's params (its default if none is stored). Give a driven parameter a sensible stored value for that case.
- Only number and integer parameters can be driven, plus `strength` on any tool that is not a geometry tool. A branch (lane or merge node) can only drive its merge `strength`. Geometry tools have no strength, but their numeric parameters can be driven.
- Every point's resulting value must lie within the min and max of what it drives, otherwise the edit is refused. The computed result is also held to those limits, and an integer parameter gets the rounded result.
- A driver follows either a signal or a recipe parameter. One that names both `signal` and `param` is refused. The signal must be one of the published signal ids.
- One recipe parameter may drive several values: any number of drivers on any nodes may name the same `param`. All of them must agree on its min, max and default, and a recipe has at most 8 parameters.
- In a pipeline file every parameter in `parameters` must be followed by at least one driver, and every driver's `param` must be declared there; either fault is refused. Parameter ids are lower-case letters, digits and underscore, starting with a letter, at most 32 characters.
- A parameter needs min below max and a default within them. In a chain, a driver `value` outside min..max is refused when the chain is validated; a value given when setting a recipe's parameters is clamped to min..max instead. A `value` written in a pipeline file is dropped on import: the knob starts at its default.
- Drivers and conditions read the source photograph before any step, so changing the steps does not change what a signal reads.
- To have one effect follow both a signal and a knob, drive two values:
  for grain, `amount` from the signal `iso` and the step's `strength`
  from the knob.

## `requires`

A pipeline may list what it needs of the software reading it. It is
optional. Export writes it complete and sorted.

| Name | Meaning |
|---|---|
| `tool.<id>@<n>` | A step uses the tool <id> with parameters of version n. n is the node's params.version when written, otherwise the tool's current version. A reader has a tool at every version up to its own. |
| `tool.recipe@1` | A step runs another recipe by name (the `recipe` step). It is named as a tool so an older reader refuses it like any tool it lacks. |
| `mask.<id>@<n>` | A branch's mask has a component with source <id>, with parameters of version n (the component's params.version when written, otherwise the source's current version). |
| `blend.<mode>` | A branch's merge, or a layer tool's `blend`, names this blend mode. It is listed for any mode that is written out, including normal. |
| `signal.<id>` | A driver follows the scene signal <id>. |
| `field.<path>` | A `when` condition reads this value, for example field.source.iso or field.scene.noise. One entry per distinct path read. |
| `spec.parameters` | Some driver follows a recipe parameter (it has `param`), so the pipeline declares `parameters`. |
| `spec.parameters.conditions` | A `when` condition names `params` (for example params.warmth > 0.5), so it depends on a recipe parameter. |
| `spec.choose` | A branch carries `choose` ("first"): among the branches of one fork that carry it, only the first whose condition holds is applied. |

The importer never warns; it either accepts a pipeline or refuses it with one sentence naming what is missing. It first checks every name in `requires` and then works out for itself what the pipeline's content uses and checks that too. So a `requires` list that is missing an entry, or absent altogether, changes nothing as long as the server has what the content uses. An extra entry is accepted silently if the server has it. Any entry the server lacks is a refusal, whether the content uses it or not: an unknown tool, mask source, blend mode, signal or condition value, a version higher than the server's, or a name that fits no pattern. A `requires` that is not a list of non-empty strings is also refused. A refusal applies to that pipeline only; the others in the file are still read.

## One recipe runs another

A step `{"tool": "recipe", "params": {"version": 1, "name": "...",
"values": {...}}}` runs the stored recipe of that name at that point,
with its knobs at the given values. See
`examples/choose_and_call.vurio-pipeline.json`.

- The name is looked up when the recipe is applied to a photograph, not
  when the file is imported. The recipes of one file may come in any
  order, and a file may call a recipe it does not carry; applying it
  fails if the name is not in the library then.
- The called recipe's own conditions are answered for the photograph.
- The step may stand in a branch. It takes `enabled` and `when`, and no
  `strength`, `blend` or `drivers`.
- `values` are fixed numbers: a knob of the calling recipe cannot be
  passed down. To put the whole called recipe on a knob, run it in a
  branch and let the merge's `strength` follow the knob.

## A look-up table travels in the file

A `lut` step applies a 3D colour table. In a pipeline file the table
itself is carried beside `pipelines`, under `luts`:

```json
{
  "format": "vurio-pipeline", "version": 1,
  "luts": {"my_look": {"name": "My look", "cube": "LUT_3D_SIZE 17\n0 0 0\n..."}},
  "pipelines": [{"name": "...", "nodes": [
    {"id": "look", "tool": "lut", "params": {"version": 1, "lut": "my_look"}, "strength": 0.7}], "edges": []}]
}
```

- The key (`my_look`) is any name you choose; a step's `params.lut` is
  that key. The server stores the table under an id of its own (a hash
  of the table) and rewrites the step to it, so never compute an id.
- `cube` is the text of a 3D `.cube` file: `LUT_3D_SIZE N` (2 to 65),
  optional `TITLE`, `DOMAIN_MIN` and `DOMAIN_MAX` lines, then N x N x N
  lines of three numbers, red changing fastest. 17 is enough for a
  smooth look; 33 for one with sharp turns in colour.
- The table is read with, and gives, encoded (sRGB) values 0 to 1. The
  values that go in are clipped to its domain; what it gives is not.
- A step that names a key the file does not carry is refused.
- `requires` needs only `tool.lut@1`; a carried table has no entry.

## Examples

| File | Shows |
|---|---|
| `examples/landscape_punch.vurio-pipeline.json` | Four steps, one branch through a sky mask with a condition, one knob that drives all of it |
| `examples/window_light.vurio-pipeline.json` | Five masked changes one after another: a gradient, an oval, a painted stroke, a range of tones, and one area subtracted from another |
| `examples/teal_amber_lut.vurio-pipeline.json` | A look-up table carried in the file, a knob on its strength, a step skipped on a black-and-white photograph |
| `examples/adaptive_develop.vurio-pipeline.json` | Values that follow scene signals, conditions |
| `examples/parametric_print.vurio-pipeline.json` | Five knobs, a condition that reads a knob |
| `examples/choose_and_call.vurio-pipeline.json` | Choose-one branches, a recipe that runs another |

## What this format cannot do yet

- A knob cannot be passed to a recipe that is called (see above).
- A shape's size cannot be given as a fraction of the width alone:
  `radial` radii are fractions of the shorter side.
- `luminance` takes a range of tones as values, not as a share of the
  picture's pixels.
- `skin` finds nothing in a black-and-white photograph; use `people` or
  `faces` there (`scene.monochrome` tells which).

- `scene.brightness` has no fixed line for "dark"; below about 0.35 is a
  reasonable one. It is the same measure as the signal `scene_brightness`.
- A value follows one signal or one knob, not a formula of several.
