---
title: Denoise and regrain
summary: Take the grain out of the plate to key and comp on a clean image, then put the plate's own grain back over the finished comp, so new parts carry the same grain as the footage.
nodes: Denoise, Keyer, Merge, MotionVectors
footage: 08_4a 200-223
---

# Denoise and regrain

## What it is

Grain gets in the way of a lot of compositing: it makes keys chatter
and mattes noisy, it smears into paint and clean plates, and anything
you blur or scale stops matching the rest of the frame. The usual fix
is to work on a denoised plate, then put the grain back at the end.

The grain that goes back is the plate's own: the plate minus its
denoised version is exactly the grain that was taken out. Added over
the finished comp, it puts the original back wherever the comp still
shows the plate (denoised plate + grain = plate), and gives new parts
(a background, a CG element, a paint fix) real grain from the same
camera. That's regrain. Matching grain with AddGrain (see "Matching
the plate's grain") is the other way to grain new parts; regrain needs
no measuring of size or response, and the grain is the real thing.

Here it's the green screen comp again, keyed from the denoised plate.
Beside it are the two ways of denoising over time, for comparison (see
"Denoising over time").

## The graph

```
Plate ─┬─► Denoise ─┬─► Key ─► ... (the green screen key) ... ─► Comp ─► Regrain (B)
       │            └─► Despill ─► ...                                     ▲
       │            └─────────────► Grain (B)                              │
       └──────────────────────────► Grain (A) ─────────────────────────────┘ (A)
```

- **Plate** (Read): the green screen footage, with its grain.
- **Denoise** (Denoise, `method` spatial): `noise` `[0.0048, 0.0044,
  0.0071]` and `response` 0.4, the plate's grain as `measure_grain`
  measures it on the screen; `size` 3. It averages each pixel with
  neighbours that differ from it by about as much as the grain, but
  not with ones across an edge, so hair stays.
- **Key**, **Despill** and the rest of the key: as in the green screen
  recipe, but from the denoised plate. The Keyer needs no `clip_black`
  here: there's no grain left on the screen to clip.
- **Grain** (Merge, `minus`: A − B): the plate (A) minus the denoised
  plate (B): the grain on its own, around 0.
- **Regrain** (Merge, `plus`, `bbox` B): the grain added over the comp.
- **Temporal** (Denoise, `method` temporal) and **MotionDenoise**
  (Denoise, `method` motion, with **Vectors**, a MotionVectors of the
  plate, in its second input): the other way to denoise, below.

## Denoising over time

Grain changes on every frame; the picture mostly doesn't. So the same
point over a few frames has the same color plus different grain, and
the median of those few values is the color without it. That's a
temporal denoise (`frames` 2: five frames, two either side). It keeps
detail that a spatial denoise can soften, because it doesn't mix a
pixel with its neighbours.

The catch is movement. `method` temporal takes the same pixel on every
frame, which is only the same point if nothing moves: on a locked-off
shot. Here the actor moves his head, and Temporal turns the hair into
smeared blocks. `method` motion follows each point from frame to frame
with motion vectors first, so the five values really are one point:
MotionDenoise keeps every strand. Where a point can't be followed
(something coming out from behind another, or leaving the frame), the
median leans on the frames that can.

To use it, add a MotionVectors on the plate and connect it to Denoise's
second input. It's slower than spatial, and on this plate spatial takes
out more grain (0.0015 against 0.0021); motion keeps the finest detail
best. Try both on your shot.

## Step by step

1. **Measure the grain** on a flat patch of the plate: `measure_grain`
   (assistant) or `puke.measure_grain` (Python), with a response found
   from two patches (see "Matching the plate's grain"). Its suggested
   AddGrain `intensity` and `response` are Denoise's `noise` and
   `response`.
2. **Denoise the plate** with them. Look at a flat patch and at the
   finest detail (hair, fabric, edges) up close: the patch should be
   smooth, the detail as sharp as before. Measure the patch again: the
   noise should be well down.
3. **If it's not clean enough**, raise `size` first (3 to 4). Raising
   `noise` above the measured level smooths more, but starts to treat
   fine detail as grain: the detail ends up in the grain layer instead
   (see step 5).
4. **Comp on the denoised plate**: key it, paint it, track it.
5. **Make the grain layer**: Merge `minus`, plate to A, denoised plate
   to B. Look at it (raise the exposure a lot, or grade it up): it
   should be even grain all over, with no outlines of the picture in
   it. Outlines mean the denoise took detail out, and the regrain will
   put that detail back, wherever it now lands.
6. **Regrain**: Merge `plus`, the comp to B, the grain to A, `bbox` B.
   Compare the new parts with the plate, zoomed in and playing.

For a locked-off shot (the camera doesn't move, and neither does the
area that matters), `method` temporal takes a median over `frames`
frames either side instead: it keeps detail perfectly where nothing
moves, but anything moving smears.

## Common mistakes

- **Denoising too hard**: plastic-looking skin, lost hair, and the lost
  detail turning up in the grain layer. Denoising is for the work, not
  for the final picture: the grain goes back anyway.
- **Forgetting to regrain**: new parts stay clean, and the denoised
  plate softer than the original. Regrain last, over the whole comp.
- **Regraining with the grain of another frame**, or a held frame: the
  grain has to move. Use the same frame's plate and denoise.
- **Moving things after the denoise** (a transform or a stabilize of
  the plate) without moving the grain layer the same way: the plate's
  grain then lands in the wrong place. Make the grain from the plate as
  it's used.
- **Temporal denoise on a moving shot**: ghosts and smears. Use
  `method` motion, or spatial; keep temporal to locked-off shots.
- **Grain that's too weak over the new parts**: the denoise leaves the
  softest part of the grain behind, so the grain layer is a bit weaker
  and finer than the plate's (here 0.0039 against 0.0051). Usually it's
  close enough; if the new parts look too clean, add a little AddGrain
  to them as well.

## Checking it

Numbers to measure (regions are `x0 y0 x1 y1` in pixels): `noise` and
`grain_size` with `measure_grain`, `min`, `max` and `mean` with
`pixel_stats`. puke's tests check the example comp against them. The
patch at 100 100 is clean green screen in the plate, and background in
the comp; 800 190 and 760 240 are in the hair.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Plate | 200 | 100 100 300 200 | G | noise | 0.0045 to 0.0057 | The plate's grain |
| Denoise | 200 | 100 100 300 200 | G | noise | ≤ 0.002 | Most of it gone (0.0015) |
| Denoise | 200 | 100 100 300 200 | G | mean | 0.256 to 0.258 | Without changing the color |
| Denoise | 200 | 800 190 900 260 | G | noise | ≥ 0.045 | The hair's detail kept (0.048 in the plate) |
| Key | 200 | 100 100 300 200 | A | max | ≤ 0.001 | A clean key of the screen, with no clip_black |
| Grain | 200 | 100 100 300 200 | G | noise | 0.0033 to 0.0045 | The grain taken out |
| Grain | 200 | 800 190 900 260 | G | noise | ≤ 0.0035 | No more in the hair than on the screen: no detail in the grain |
| Regrain | 200 | 100 100 300 200 | G | noise | 0.0033 to 0.0045 | The background now has the plate's grain |
| Regrain | 200 | 100 100 300 200 | G | mean | 0.129 to 0.131 | Without changing its color |
| MotionDenoise | 205 | 100 100 300 200 | G | noise | ≤ 0.0025 | Over time, the grain is mostly gone too (0.0021, from 0.0051) |
| MotionDenoise | 205 | 100 100 300 200 | G | mean | 0.254 to 0.256 | Without changing the color |
| MotionDenoise | 205 | 760 240 840 320 | G | noise | ≥ 0.093 | The moving hair keeps its detail (0.0973; 0.1001 in the plate) |
| MotionDenoise | 205 | 760 240 840 320 | G | max | ≥ 1.18 | and its bright strands (1.215; 1.310 in the plate) |
| Temporal | 205 | 760 240 840 320 | G | noise | ≤ 0.088 | Not following the movement smears the hair (0.0816) |
| Temporal | 205 | 760 240 840 320 | G | max | ≤ 1.15 | and dims its bright strands (1.082) |

By eye: view the Grain node with the exposure raised a lot: even grain,
no picture. Compare Temporal and MotionDenoise on frame 205, zoomed in
on the back of the head. Then play the Regrain node zoomed in on the hair over the
background.

## Going further

- **Paint and clean plates**: paint on the denoised plate (strokes
  don't need to match the grain), then regrain.
- **Grain that follows the comp's brightness**: where the new part is
  much brighter or darker than the plate was, the plate's grain is the
  wrong strength there. Multiply the grain by (comp ÷ denoised plate)
  raised to the response, or grain those parts with AddGrain instead.
