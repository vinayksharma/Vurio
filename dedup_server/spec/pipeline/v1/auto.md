# Auto

Auto looks at one photograph and writes a short chain of ordinary steps
that corrects it. Nothing in the result is special to Auto: it is tools,
one fork with masked branches, and one parameter, all as `README.md`
describes them. This file says what Auto measures, what each measurement
leads to, and how the result sits in a photograph's chain, so that
another implementation given the same picture, regions and scene kinds
arrives at the same plan. `auto_conformance.json` holds pictures with the
readings and the plan each must give.

## What Auto is given

| Input | What it is |
|---|---|
| The picture | The photograph as it came, with no step of its chain applied, no larger than 512 pixels on its longer side, 8-bit sRGB. Brightness below means Rec. 709 luma of the encoded values, 0 to 1. |
| Regions | Coverage, 0 to 1 per pixel, of `sky`, `people` and `subject`, from the same detectors the mask sources of those names use. Any may be absent. `people` is used only when a face was found too. |
| Scene kinds | Which of `sunset`, `night`, `fog`, `snow`, `indoor` hold (below). May be none. |
| Noise | The scene signal `noise`, 0 to 1; absent when unknown. |

A region counts where its coverage is over 0.5, and gives readings only
when that is at least 3% of the frame. Skin is the part of `people`
whose colour is a skin colour.

## Readings

| Reading | Condition value | How it is measured |
|---|---|---|
| `brightness` | `scene.brightness` | Median brightness of the picture. |
| `range` | `scene.range` | Brightness at the 99th percentile less that at the 1st. |
| `clipped_highlights` | | Share of pixels whose brightest channel is 0.985 or more. |
| `clipped_shadows` | | Share of pixels whose brightness is 0.015 or less. |
| `haze` | `scene.haze` | The dark channel (the least of R, G, B, then the least over a square window of `max(3, longer side / 34)` pixels, made odd), its median over the ground, divided by 0.45 and limited to 0 to 1. The ground is everything but the sky, drawn in from the sky's edge. Read only when a sky is known: without one the picture is not known to be outdoors. |
| `noise` | `scene.noise` | As given. |
| `sky.share`, `sky.brightness`, `sky.clipped` | `content.sky`, `content.sky_brightness`, `content.sky_highlights` | The sky's share of the frame, its median brightness, and the share of it clipped. |
| `ground.brightness` | `content.ground_brightness` | Median brightness of what is not sky, when a sky is known. |
| `subject.share`, `subject.brightness` | `content.subject`, `content.subject_brightness` | The same for the subject. |
| `skin.share`, `skin.brightness` | `content.skin`, `content.skin_brightness` | The same for skin. |
| `tilt` | `scene.tilt` | The angle, in degrees clockwise, of the sky's lower edge fitted as a line. As a condition value it is present only when the fit is believed (confidence 0.7 or more). |

A picture that is nearly all black (its 99th percentile of brightness
under 0.1) gives no readings and no plan.

## Scene kinds

A kind is decided by the photograph's CLIP image embedding (ViT-B/32,
the one Vurio's search uses) against two sentences. With all three
embeddings of unit length,

    score = image · is  −  image · is_not  −  margin

and the kind holds when the score is 0 or more. A photograph with no
embedding has no kinds.

| Kind | Condition value | is | is_not | margin |
|---|---|---|---|---|
| `sunset` | `scene.sunset` | a photo of a sunset or sunrise, the sky orange and red | a photo taken in the middle of the day | 0.005 |
| `night` | `scene.night` | a photo taken at night | a photo taken in daylight | 0.02 |
| `fog` | `scene.fog` | a photo of fog or mist | a photo taken on a clear day | 0.045 |
| `snow` | `scene.snow` | a photo of snow covering the ground | a photo of a place without snow | 0.03 |
| `indoor` | `scene.indoor` | a photo taken indoors under warm lamp light | a photo taken outdoors in daylight | 0.03 |

The margins were set on 211 photographs. That set has one sunset, one
night scene, many lamp-lit rooms, and no fog or snow: the margins of
`fog` and `snow` are set to keep everything in it out, and are not yet
proven on pictures that should be let in.

## The plan

Auto works through the rows below in order, on a working copy of the
picture. A row that fires applies its step to the working copy, so each
later row measures the picture as the earlier steps left it. The steps
appear in the chain in this order, except Denoise, which is planned last
and placed first.

A row marked *verified* is tried, measured, and kept only if the stated
thing got better and the stated thing did not get worse. If it fails it
is tried once more at half the values, then dropped.

| # | Step | Fires when | Values | Kept when (verified rows) |
|---|---|---|---|---|
| 1 | `white_balance` | The picture is not of one hue; not `sunset`, not `night`. The cast is read from the pixels that are nearly grey. | Temperature and tint that take most of the cast out. `indoor`: half the temperature correction is kept back. | |
| 2 | `dehaze` | `haze` is 0.35 or more and under 0.95; the 1st percentile of brightness is 0.07 or more; the sky is at least 10% of the frame; not `fog`, `snow` or `night`. | `amount` = (haze − 0.25) × 0.8, within 0.08 to 0.35. | `haze` fell by a tenth or more and blocked shadows rose by no more than 1% of the frame. |
| 3 | `levels` | The tones do not reach black and white, or the middle sits dark or bright. | `in_black` and `in_white` at the ends of the tones (`in_black` no higher than 0.12); `gamma` to bring a dark median toward the middle. `night`: the middle is not lifted. | |
| 4 | `bright_contrast` | After Levels the tones are still bunched (their spread under 0.15). | `contrast` up to 0.2. | |
| 5 | `local_tone` (shadows) | `range` is 0.85 or more and 20% or more of the picture is under 0.12; not `night`. | `shadows` = 0.15 + (that share − 0.2), within 0.15 to 0.45. | That share fell by a tenth or more and clipped highlights rose by no more than 0.5% of the frame. |
| 6 | Sky branch | The sky is 15% of the frame or more, its brightness (as the photograph came) 0.78 or more, under 25% of it clipped, and either 2% or more of it clipped or it is brighter than the ground by 0.3 or more; not `snow`, not `fog`. | `local_tone` `highlights` = −(0.2 + 2 × clipped), within −0.2 to −0.6. When brighter than the ground by 0.3 or more, also `exposure` `ev` = −(0.15 + brightness − 0.78), within −0.15 to −0.35, to the nearest 0.05. | The sky got darker and its brightness stayed over 0.6. |
| 7 | Skin branch | Skin brightness under 0.35; not `night`. | `exposure` `ev` = (0.45 − brightness) × 1.5, within 0.15 to 0.5, to the nearest 0.05. | Skin got brighter by 0.02 or more and clipped highlights rose by no more than 0.5% of the frame. |
| 8 | Subject branch | No skin branch was kept; the subject is 60% of the frame or less, darker than the median of what is around it by 0.15 or more, and under 0.4; not `night`. | `exposure` `ev` = 2 × that difference, within 0.2 to 0.5, to the nearest 0.05. | As for skin, on the subject. |
| 9 | `saturation` | The picture is not of one hue and its colour is weaker or heavier than ordinary. | `amount` within −0.15 to 0.15. | |
| 10 | `denoise` (placed first) | `noise`, scaled up by how far Levels stretched the tones, is 0.45 or more, and the picture is not of one hue. | `luminance` = (noise − 0.35) × 0.3, within 0.03 to 0.18; `color` = (noise − 0.3) × 0.6 + 0.1, at most 0.5; `detail` 0.85, so that brightness is smoothed only where the picture is flat. | |
| 11 | `sharpen` | `noise` (scaled as above) is under 0.8 or unknown. | `amount` 0.35; with Denoise, `amount` 0.2 and `threshold` 0.01. | |

Rows 6 to 8 are branches of one fork (`"tool": "split"`), each through
the mask source of its name (`sky`, `skin`, `subject`), merged `normal`
at strength 1. A step is left out when its values come to the tool's
defaults.

### Rows 1, 3, 4 and 9 in full

In these, a pixel is *lit* when its brightest channel is over 2.5/255,
`high` and `low` are a pixel's brightest and darkest channel, its
*saturation* is (high − low) / high, and percentiles are over lit
pixels. Values are rounded to two decimals (`in_black`, `in_white` to
three) before they are compared with a threshold or written.

**One hue.** The picture is of one hue (a black-and-white picture, toned
or not) when (R − G) / Y and (B − G) / Y, with Y the brightness and at
least 0.05, each have a standard deviation under 0.025 over the pixels
of brightness between 0.1 and 0.9 (or those pixels are under 2% of the
frame). Rows 1, 9 and 10 skip such a picture.

**1. White balance.** *Usable* pixels are lit, with brightness between
0.15 and 0.85 and `high` under 0.98. "The cast of" a set of pixels is
the temperature and tint for which `white_balance` (`rendering.md`)
turns their mean colour grey. The picture is *leafy* when a quarter or
more of its lit pixels are usable, of saturation 0.15 or more, and green
(G the largest channel). The first of these that applies decides:

1. The usable pixels of saturation under 0.15 are at least 6% of the
   lit pixels: temperature = 0.85 × their cast's, within ±0.5; tint =
   0.6 × their cast's, within ±0.2.
2. Otherwise, a leafy picture gets no step.
3. Otherwise, the usable pixels of saturation under 0.3 are at least
   10% of the lit pixels: no step if their cast's tint is over 0.6 of
   its temperature in size; else temperature = 0.85 × it, within ±0.66,
   and tint = 0.85 × it, within ±0.3.
4. Otherwise, take the cast of the usable pixels darker than the median
   brightness, of those at or above it, and of all of them. No step
   unless the first two temperatures have the same sign and are each
   0.22 or more in size, and the third cast's tint is no more than 0.6
   of its temperature. Then temperature = 0.35 × the third's, within
   ±0.26, and tint = 0.

In a leafy picture a tint above 0 is set to 0. `indoor` halves the
temperature. The step is written when either value is 0.04 or more in
size.

**3. Levels.**

    black  = min(1st-of-200 percentile of brightness, 2nd percentile of low)
    black  = (black − 0.005) × 0.85, within 0 to 0.12; under 0.01 → 0
    white  = 99.5th percentile of high + 0.005, within 0.4 to 1; over 0.99 → 1
    m      = median brightness
    median = (m − black) / (white − black), within 0.02 to 0.98
    target = m / white, within 0.02 to 0.98
    target < 0.38 and not night:  target += 0.6 × (0.38 − target)
    target > 0.75:                target −= 0.3 × (target − 0.75)
    gamma  = ln(median) / ln(target), within 0.85 to 1.5; within 0.03 of 1 → 1

("1st-of-200" is the 0.5th percentile.) The step is `in_black` = black,
`in_white` = white, `gamma`; it is left out when all three are the
defaults. Its *stretch*, which row 10 scales noise by, is
max(1, gamma) / (white − black), and noise is multiplied by
max(1, stretch / 1.5), to at most 1.

**4. Contrast.** With `spread` the standard deviation of brightness (at
least 0.02): nothing when spread is 0.15 or more. Otherwise

    room   = min(0.5 / (0.5 − 2nd percentile of low), 0.5 / (98th percentile of high − 0.5)) − 1
    amount = min((0.18 / spread − 1) × 0.6, room), within 0 to 0.2

written as `bright_contrast` `contrast` when 0.03 or more.

**9. Saturation.** With `s` the mean saturation of the pixels whose
brightness is between 0.1 and 0.9 (nothing when those are under 2% of
the frame, or s is under 0.04):

    s < 0.11:  amount =  (0.13 / s − 1) × 0.5, at most 0.15
    s > 0.45:  amount = −(s − 0.45) × 0.5, at most 0.15 in size

written when 0.05 or more in size.

## In a photograph's chain

- **One group.** The steps carry one group named `Auto`. Asking for Auto
  again replaces the group; it does not add a second.
- **Under the look.** The group goes at the front of the chain, after
  any geometry steps that are already first and before everything else.
  Auto measures the photograph, not the look on it.
- **One parameter.** Every number Auto set follows one parameter,
  `auto`, 0 to 1.5, default 1: at 0 each value is the tool's default
  (the photograph as it was), at 1 what Auto worked out, at 1.5 half as
  far again, within the tool's range. Each branch's merge strength
  follows it too: 0 at 0, 1 from 1 on.
- **Notes.** Each step and each branch has a `note`, one line saying
  what Auto saw that led to it. The group's first step has `saw`, a list
  of lines with every reading. Both are for people; a reader may drop
  them.
- **Geometry.** When the lens is known and the chain has no lens step,
  Auto puts a `lens` step first. When the chain has no geometry at all
  and a horizon's tilt is believed, Auto puts `rotate` and the `crop`
  that a straighten needs first. These are outside the group, so
  removing the group does not move the frame. Each carries
  `"auto": {"params": {...}}`, the values Auto wrote. While a step's
  values still equal those, the next Auto takes it away and decides
  again; once the user has changed it, it is the user's and stays.

## The vectors

`auto_conformance.json`: each vector has a picture, the regions as
rectangles, the kinds that hold and the noise, then the readings and the
plan (tools and their values in order, branches by mask source).
Readings agree within `reading_tolerance`, values within
`value_tolerance`; the tools, their order and the branches agree
exactly. The vectors do not cover the skin branch, the contrast and
saturation rows, or geometry: those need a skin detector, or a lens
database, that a vector cannot carry.
