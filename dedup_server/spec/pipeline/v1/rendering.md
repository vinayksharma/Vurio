# What a pipeline does to pixels

Version 1 of the Vurio pipeline specification, rendering part. The
schema (`pipeline.schema.json`) says what a pipeline file may contain and
the conditions part (`environment.yaml`, `conformance.json`) says when a
step runs. This document says what the steps that run do to the picture.

It is normative where it gives a formula. An engine conforms when it
renders every vector of `render_conformance.json` to within the
tolerance given there, **1/1024** of the encoded range per value. That is
a tolerance and not bit equality on purpose: an engine may reorder, merge
or approximate as long as the picture stays inside it.

The reference engine reports the two facts below from `DescribeTools`:

| Field | Value |
|---|---|
| `working_space` | `linear-srgb` |
| `engine_epoch` | `2` |

`engine_epoch` is raised whenever anything in this document changes what a
pipeline renders. A render kept under another epoch is stale.

Until the first release the look may still change; from the first release
on, a tool's formula changes only with a new version of that tool and an
existing vector is never edited.

## 1. Pixel values

**Working space.** Linear light with the sRGB (Rec. 709) primaries and
white point, named `linear-srgb`. Values are real numbers and are not
bounded: between two steps a value may be below 0 or above 1.

**Encoded values** are what a JPEG stores. `E` is the sRGB transfer
function and `L` its inverse:

    E(x) = 12.92·x                       for 0 ≤ x ≤ 0.0031308
           1.055·x^(1/2.4) − 0.055       for x > 0.0031308
    L(v) = v / 12.92                     for 0 ≤ v ≤ 0.04045
           ((v + 0.055) / 1.055)^2.4     for v > 0.04045

Both are extended to all reals as odd functions, `E(−x) = −E(x)` and
`L(−v) = −L(v)`, so a change made on encoded values stays invertible
below black and above white. An engine's `E` and `L` are accurate to 1e-5
of the encoded range for linear values from −0.5 to 4.

**In.** A decoded picture (8 or 16 bits a channel) is divided by its
maximum code and passed through `L`. The source's colour profile is not
read: the numbers are taken as sRGB.

**Out.** Once, when the pipeline ends: linear values are clipped to 0..1,
passed through `E`, and rounded to the nearest code of the output depth.
No dither. This is the only clip a pipeline has, apart from the tools
that clip their own *input* and say so in §3.

**Finite guard.** After every step, a value that is not finite becomes 0
and values are held to −16..+64 linear. This guards against runaway
numbers; it is not part of any look and a conforming pipeline on a real
photograph does not reach it.

**Luminance.** `Y = 0.2126·R + 0.7152·G + 0.0722·B` of linear values.
"Encoded luma" below is the same weights applied to encoded values.

## 2. Order

A pipeline is a graph from `in` to `out`. Its nodes run in the order the
edges give. A node that is off, whose condition is false, or whose
parameters change nothing does not run. A driver replaces a parameter's
stored value with the value it gives for the photograph before anything
is rendered, so this document only ever sees numbers.

This document speaks of *splits* and *lanes*, the form a pipeline runs
in. A pipeline file writes the same thing as forks, branches and merge
nodes: the branches that fork from one step are the lanes of one split,
each merge node being a lane's mask, blend and strength; a branch that
forks from a merge node starts a new split there.

A *split* node holds lanes. Every lane starts from the picture entering
the split. The lanes are merged into that picture in their order: the
second lane is merged over the result of the first, but its own steps
never see the first (§5).

## 3. Steps that work on one pixel

Each of these is a function of one pixel's value alone. They are defined
by three primitive operations:

| Primitive | Meaning | Works on |
|---|---|---|
| matrix | `out = M·in + o`, `M` 3×3, `o` a 3-vector | linear values |
| affine | per channel `E(out) = a·E(in) + b` | encoded values |
| curve | per channel `E(out) = f(clip01(E(in)))` | encoded values, input clipped to 0..1 |

A curve is the only primitive that clips, and it clips what it reads, not
what it writes. Matrices below are written with rows and columns in R, G,
B order.

| Tool | Primitive | Definition |
|---|---|---|
| `exposure` | matrix | every channel × `2^ev`: photographic stops |
| `white_balance` (v2) | matrix | gains `gR = 2^(2t)`, `gB = 2^(−2t)`, `gG = 2^(−tint)` with `t` = `temperature`, all three then divided by `0.2126·gR + 0.7152·gG + 0.0722·gB`, so the luminance of a neutral is kept |
| `saturation` | matrix | `Y + s·(in − Y)`, `s = 1 + amount` |
| `hue` | matrix | `toRGB · R(degrees) · toYIQ`, where `toYIQ` has rows (0.299, 0.587, 0.114), (0.596, −0.274, −0.322), (0.211, −0.523, 0.312), `toRGB` has rows (1, 0.956, 0.621), (1, −0.272, −0.647), (1, −1.106, 1.703), and `R(θ)` turns the second and third components by θ: rows (1, 0, 0), (0, cos θ, −sin θ), (0, sin θ, cos θ) |
| `monochrome` | matrix | `grey = wR·R + wG·G + wB·B`; each output channel is `grey·(1 − a + a·Tc)`. The weights are the preset's (below) or, for `custom`, `red`, `green`, `blue`; either way divided by their sum (a sum of 0 means the luminance weights). `a` = `tint_amount`, `T` = the colour of HSV (`tint_hue`, 0.35, 1). Nothing when `enabled_mono` is off |
| `color_filter` | matrix | per channel gain `(1 − d) + d·Cc·k`, `d` = `density`, `C` = the colour of HSV (`hue`, `saturation`, 1), `k = 1 / (0.2126·CR + 0.7152·CG + 0.0722·CB)` |
| `channel_mixer` | matrix | the 3×3 as entered: `red_r`, `red_g`, `red_b` are the red output's weights of the red, green and blue inputs, and so on |
| `bright_contrast` | affine | `a = 1 + contrast`, `b = 0.5 − 0.5·a + brightness`: contrast turns about encoded mid-grey |
| `gamma` | curve | `f(v) = v^(1/gamma)` |
| `levels` | curve | `t = clip01((v − in_black) / max(in_white − in_black, 1e-6))`, `f(v) = clip01(out_black + t^(1/gamma)·(out_white − out_black))` |
| `curves` | curve | per channel `f(v) = channel(rgb(v))`: the master curve, then the channel's own |
| `color_grade` | kernel | on encoded values, below |
| `lut` | kernel | a 3D table read with encoded values, below |

Monochrome presets, as (red, green, blue) before the division by their
sum: `neutral` (0.2126, 0.7152, 0.0722), `red_filter` (0.7, 0.2, 0.1),
`orange_filter` (0.6, 0.3, 0.1), `yellow_filter` (0.4, 0.5, 0.1),
`green_filter` (0.2, 0.7, 0.1), `blue_filter` (0.1, 0.2, 0.7).

A curve given by points (`curves`) is the monotone cubic Hermite
interpolant through them with Fritsch–Carlson tangents: the end tangents
are the end segments' slopes, an inner tangent is 0 where the slopes on
its two sides differ in sign and otherwise their harmonic mean weighted
by `2·h1 + h0` and `h1 + 2·h0` (`h0`, `h1` the widths of the segments
before and after). Left of the first point and right of the last it is
constant.

**`color_grade`.** With `v` the pixel's encoded values and
`l = clip01(encoded luma of v)^(2^(−balance))`, the three ranges weigh
`wS = (1 − l)²`, `wM = 2·l·(1 − l)`, `wH = l²`. For each range `r` with
hue `h`, amount `a` and luminance `u`: `C` = the colour of HSV (`h`, 1, 1),
`lc` its encoded luma, and every channel `c` gains
`w_r·((C_c − lc)·a/2 + u/4)`. The result is encoded and is not clipped.

**`lut`.** `params.lut` names a table: N × N × N entries of R, G, B with
a domain `min`, `max` per channel (0 and 1 when the file gives none). The
table is the content of a 3D `.cube` file (Adobe's Cube LUT specification
1.0): entry (r, g, b) is the `((b·N + g)·N + r)`-th of the file, red
changing fastest. A pipeline file carries the tables its steps name under
`luts`, each as the text of its `.cube` file. With `v` the pixel's encoded R, G, B, per channel `c`:

```
t_c = clip01((v_c − min_c) / (max_c − min_c)) · (N − 1)
i_c = min(floor(t_c), N − 2)          f_c = t_c − i_c
out = Σ over a, b, c in {0, 1} of
      entry(i_r + a, i_g + b, i_b + c) · w(a, f_r) · w(b, f_g) · w(c, f_b)
      with w(0, f) = 1 − f and w(1, f) = f
```

That is trilinear interpolation between the eight entries around the
colour. The input is clipped to the domain (the tool reads 0..1 of it
only); the output is the table's own numbers, taken as encoded values,
and is not clipped. A step that names no table, or a table the engine
does not have, changes nothing. A 1D table and a table for values that
are not display-referred sRGB (a camera's log encoding) are not what
this reads: the first is refused, the second is read as if it were sRGB.

**Strength and blend of a step.** Every step has a `strength` `s` (1 when
absent) and a `blend` (`normal` when absent). With `normal`, the result
is `in + s·(f(in) − in)`, taken in the domain the primitive works on: on
linear values for a matrix, on encoded values for an affine, a curve,
`color_grade` and `lut`. Any other blend is §4.

## 4. Blend modes

`normal` keeps the step's (or the lane's) result.

`linear_add` adds linear values: `out = base + top`. Nothing is clipped.

Every other mode is defined on a perceptual scale. Both pictures are
taken as encoded values clipped to 0..1, the mode is applied, and the
result is brought back with `L`. With `b` the base and `t` the top, per
channel:

| Mode | Result |
|---|---|
| `multiply` | `b·t` |
| `screen` | `b + t − b·t` |
| `hard_light` | `2·t·b` when `t ≤ 0.5`, else `1 − 2·(1 − t)·(1 − b)` |
| `overlay` | `hard_light` with `b` and `t` exchanged |
| `soft_light` | `b − (1 − 2t)·b·(1 − b)` when `t ≤ 0.5`, else `b + (2t − 1)·(d − b)` with `d = ((16b − 12)·b + 4)·b` when `b ≤ 0.25`, else `√b` |
| `darken`, `lighten` | `min(b, t)`, `max(b, t)` |
| `difference` | `|b − t|` |
| `exclusion` | `b + t − 2·b·t` |
| `color_burn` | 1 when `b ≥ 1`; else 0 when `t ≤ 0`; else `1 − min(1, (1 − b)/t)` |
| `color_dodge` | 0 when `b ≤ 0`; else 1 when `t ≥ 1`; else `min(1, b/(1 − t))` |
| `add` | `b + t` |

`hue`, `saturation`, `color` and `luminosity` are the non-separable modes
of the W3C Compositing and Blending specification, with its `Lum`
(0.3, 0.59, 0.11), `Sat`, `SetLum`, `SetSat` and `ClipColor`: `hue` is
`SetLum(SetSat(t, Sat(b)), Lum(b))`, `saturation` is
`SetLum(SetSat(b, Sat(t)), Lum(b))`, `color` is `SetLum(t, Lum(b))`,
`luminosity` is `SetLum(b, Lum(t))`.

For a step, the base is the step's input and the top its result; then
`strength` keeps that share of the blend: `in + s·(blend − in)`, on
encoded values (on linear values for `linear_add`).

## 5. Lanes and masks

A lane has a mask, steps, a blend and a strength. Its mask gives every
pixel a coverage from 0 to 1. The lane's steps run on the picture that
entered the split, and the lane is merged on linear values:

    trunk = trunk + coverage·strength·(blend(trunk, lane) − trunk)

where `blend` is §4 with the trunk as base and the lane's picture as top.

A lane inside a lane reaches only where its parent does: its merge
happens inside the parent's picture, which is itself merged through the
parent's coverage.

A mask that depends on the picture reads the picture entering the split.
`luminance` and `color_range` read *encoded* values, so their parameters
mean what a person sees (a luminance mask from 0.5 covers what looks
half bright or brighter). `skin` is the `people` detection multiplied
by a colour test on encoded values. Geometric masks (`full`, `linear`,
`radial`, `brush`) and the other detected masks do not read pixel
values. A mask's coordinates are
fractions of the picture before any geometry step, so a mask stays on
the same part of the picture when a step above it turns or crops.

## 6. Steps that read their surroundings, and geometry

| Tool | Works on | Notes |
|---|---|---|
| `vignette` | linear | each pixel × `1 − amount·falloff`: light taken away (or added) towards the edges |
| `blur` | linear | Gaussian; with `linear` off, the encoded values are blurred instead |
| `sharpen` | encoded | `in + amount·(in − blurred)`, the difference dropped per channel where it is not above `threshold` |
| `clarity`, `dehaze`, `grain`, `luma_key` | encoded | |
| `local_tone`, `texture` | encoded | given below |
| `hsl` | encoded, input clipped to 0..1 | works in HSV, which needs 0..1 |
| `denoise` | encoded, input clipped to 0..1 | non-local means on 8-bit values; with `detail` above 0, brightness is put back where the picture has texture (below) |
| `crop` | either | a cut: no value changes |
| `rotate`, `perspective`, the fit to a size | linear | resampled on linear values |
| `lens` | linear | given below; measured on the picture before any crop or turn |

A radius or size given as a fraction is a fraction of the shorter side of
the picture the step receives.

`vignette`'s falloff, for the centre of pixel (x, y) of a `w`×`h`
picture: `nx = 2(x + ½)/w − 1`, `ny = 2(y + ½)/h − 1`,
`rE = √(nx² + ny²)`, `rC = √((nx·w/2)² + (ny·h/2)²) / (min(w, h)/2)`,
`r = rE + (rC − rE)·roundness`, `lo = √2·midpoint`,
`hi = lo + √2·max(feather, 0.01)`, `t = clip01((r − lo)/(hi − lo))`,
`falloff = t²·(3 − 2t)`.

**`local_tone`** (shadows, highlights, whites, blacks). Shadows and
highlights are decided by a pixel's surroundings, so the detail inside a
shadow or a bright sky keeps its contrast. With `v` the pixel's encoded
values and `Y'` the encoded luma of the picture:

    B  = the guided filter of Y' against itself, box radius r, eps 0.01
    b  = clip01(B)
    wS = 1 − smooth(0, 0.6, b)        wH = smooth(0.4, 1, b)
    v1 = v · 2^(1.25·shadows·wS + 0.75·highlights·wH)
    l  = clip01(encoded luma of v1)
    out = v1 · (1 + 0.25·whites·l²) + 0.12·blacks·(1 − l)³

`smooth(lo, hi, x)` is `t²·(3 − 2t)` with `t = clip01((x − lo)/(hi − lo))`.
`r` is `radius` of the shorter side in pixels, rounded, at least 1. The
guided filter (He, Sun and Tang) with a picture `I` as its own guide is,
with `mean` a box average over (2r+1)² pixels, borders reflected:
`a = var(I) / (var(I) + eps)`, `c = mean(I) − a·mean(I)`,
`B = mean(a)·I + mean(c)`, where `var(I) = mean(I²) − mean(I)²`. An
engine may find `a` and `c` on a reduced copy of `I`. Nothing is
clipped: a value above white comes back under it when the highlights
are held back, and blacks below 0 lower values under black.

**`texture`.** The detail between the finest (noise) and the coarse
(`clarity`). With `Y'` the encoded luma and `s = max(0.8, radius of the
shorter side in pixels)`:

    d   = gauss(Y', s/4) − gauss(Y', s)
    m   = gauss(|d|, 2s)
    d'  = d / (1 + |d|/0.1) / (1 + (m/0.03)²)
    out = in + g·d'  on every channel;  g = 1.5·amount if amount > 0, else amount

`gauss(·, σ)` is a Gaussian blur of standard deviation σ pixels; below
0.3 it is no blur. The first division makes strong detail count for less
than a weave. `m` is how much of the band there is around the pixel:
beside a hard edge it is large for a few radii, and the second division
takes away what would be the halo of an unsharp mask there.

**`lens`** (distortion, colour fringes and vignetting of the lens the
picture was taken with). The numbers are the step's own; a lens profile
is only a way of filling them in, so a file renders the same wherever
it is read. Everything is measured on the base, the picture before any
crop or turn, wherever the step stands: with `n` a point of the base in
0..1 and `W`:`H` the base's shape,

    u = (2·hx·(nx − ½), 2·hy·(ny − ½)),  hx = W/min(W, H),  hy = H/min(W, H)

so `|u|` is 1 at the middle of the long edge and `R = √(hx² + hy²)` at
the corner. On linear values, in this order:

    1. every pixel, at its own u, is multiplied by
         1 / max(0.1, 1 − v1·ρ² − v2·ρ⁴ − v3·ρ⁶),   ρ = |u|/R
    2. the result at u is read from
         x  = k·u,  r = |x|
         x' = x·(1 + c·r + b·r² + a·r³)                 green
         x'·(1 + ca_red  + ca_red_edge·|x'|²)           red
         x'·(1 + ca_blue + ca_blue_edge·|x'|²)          blue

`v1`, `v2`, `v3` are `vignetting`, `vignetting_r4`, `vignetting_r6`
(positive brightens the corners); `b`, `a`, `c` are `distortion`,
`distortion_r3`, `distortion_r1` (negative `b` straightens barrel
distortion). `k` is 1 with `fill` off. With it on, `k` is the value in
[0.5, 2] up to which `x'` of every point on the base's border is inside
the base and `1 + 2c·r + 3b·r² + 4a·r³ > 0` at `r = k·R`: found by
trying `k` upward from 0.5 in steps of 1/64, then bisecting the step
where it first fails, with 33 evenly spaced points on each side of the
border; 1 when `a`, `b` and `c` are 0. Reading is Lanczos with four
lobes, each channel at its own place, the edge of the picture the step
received repeated for the filter's reach; a place more than half a pixel
outside that picture is black. The canvas keeps its size. `profile` is a label and
changes nothing. A mask placed on the base is not moved by this step.

**Resampling.** Area averaging when a picture is shrunk by more than 2,
otherwise Lanczos with four lobes; always on linear values. Geometry
steps that follow one another are one map and are resampled once; a crop
or a quarter turn alone moves whole pixels and resamples nothing. A
straighten angle must be followed by a crop that lies inside the turned
picture.

The remaining tools of this section are defined by the reference engine
and held by the vectors; this version of the document describes them and
does not yet give them as formulas.

## 7. What does not go through any of this

Scene signals, the fields a condition reads, histogram facts and
detectors read the source picture's encoded values, before any step.
Changing a pipeline's steps does not change what its conditions and
drivers see.

Aids for looking at a lane (a lane shown alone over grey, its coverage as
a tint, a dimmed thumbnail) are drawn on encoded values and are not part
of a render.

## 8. The vectors

`render_conformance.json` holds, for each vector, a 16×16 picture of
linear values (R, G, B, row by row; some go below 0 and above 1), the
graph of a pipeline, and the picture that pipeline leaves as encoded
values after the one clip, with its size (a crop or a turn changes it).

There is a vector for every tool at two settings, for every blend mode,
for strength below 1 on a matrix, on a curve and on a blend, for lanes
(a luminance mask, two lanes, a lane inside a lane, light added), and for
the clip: a pipeline with no step, one that leaves 0..1 and comes back,
one that is clipped at the end, values outside 0..1 passed through
matrices and an affine, and a curve reading them. A vector whose pipeline
has a `lut` step carries the table in `luts`, as a pipeline file does.

The reference engine is held to them twice: as it compiles a pipeline
(steps merged, lanes without their own copy of the picture, a row of
geometry as one resampling), and with nothing merged.

### `denoise`: keeping detail

With `detail` at 0 the result is the smoothed picture `S` as it is. Above
0, with `P` the picture before, `Y(·)` Rec. 709 luma of the encoded
values:

    soft   = Gaussian blur of Y(P), sigma 1 pixel
    spread = standard deviation of soft over the 7 x 7 pixels around each pixel
    floor  = the 10th percentile of spread over every fourth pixel of every fourth row, at least 0.5/255
    t      = (spread − 1.5·floor) / (2·floor), within 0 to 1
    w      = Gaussian blur of t²·(3 − 2t), sigma 1.5 pixels
    out    = S + detail · w · (Y(P) − Y(S)),  the same amount added to R, G and B, then clipped to 0..1

The smoothest tenth of the picture sets what counts as noise; a place
with several times that spread is texture, and gets its brightness back.
Colour stays as smoothed everywhere.
