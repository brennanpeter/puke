---
title: Matching the plate's grain
summary: Give clean elements (a CG or painted background, a drawn sign, a render) the same grain as the footage, measured from the plate, so they don't look pasted on.
nodes: AddGrain, Constant, Merge
footage: 08_4a 200-223
---

# Matching the plate's grain

## What it is

Every frame of real footage has grain: film grain, or a digital
camera's sensor noise, moving on every frame. Anything you add that
didn't come from that camera (a CG render, a background, a painted
patch, a drawn sign) is perfectly clean, and next to the grainy plate
it looks flat and pasted on, most of all when the shot plays.

The fix is to add grain to the clean parts only, matched to the plate:
the same size, the same strength, and changing with brightness the same
way. AddGrain makes grain from three settings per channel, and
`measure_grain` measures them from a flat patch of the plate.

Here it's the green screen comp from the "Green screen key and despill"
recipe: the actor is real footage and already has grain, but the
background is a flat color. Only the background gets grain.

## The graph

```
(the green screen key, as in its recipe)          Premult ──► Comp (A)
Background ──► BackgroundGrain ───────────────────────────► Comp (B)
```

- **Background** (Constant): the clean background (in a real shot, a
  render or a matte painting).
- **BackgroundGrain** (AddGrain): grain matched to the plate:
  - `size` `[0.7, 0.85, 0.95]`: the grain's width in pixels, per
    channel. This camera's grain is very fine: about one pixel.
  - `intensity` `[0.0048, 0.0044, 0.0071]`: its strength (standard
    deviation) where the image is mid-gray, 0.18.
  - `response` 0.4: how much stronger it gets in brighter areas:
    intensity × (value ÷ 0.18) ^ response. Measured from two patches.
- **Comp** (Merge, `over`): the keyed actor over the grained background.

## Step by step

1. **Find a flat patch** in the plate, with no detail of its own: a
   clean area of green screen, sky, a plain wall, out-of-focus
   background. At least 24 pixels each way; bigger measures better
   (here 200 × 100). Avoid edges, texture and tracking markers: they
   count as grain.
2. **Measure it.** Assistant: `measure_grain` on the plate over the
   patch. Python: `puke.measure_grain(image)`. It gives each channel's
   mean, `noise` (the grain's standard deviation) and `size`, and the
   AddGrain settings that match them.
3. **Find the response** from a second flat patch of a different
   brightness, the further apart the better (here a darker strip of
   screen at the top, and the brighter floor):
   response = log(noise2 ÷ noise1) ÷ log(mean2 ÷ mean1). Do it for each
   channel and take a value in between. Without a second patch, start
   with 0.5 for digital footage, 1 for film. Then measure again with
   that response for the intensity.
4. **Add AddGrain to the clean element only**, before it's merged: here
   the background. For a premultiplied element (a CG render with
   alpha), AddGrain grains it through its alpha, so the grain stops at
   its edges.
5. **Check it**: measure the grained element where it's flat; at the
   same brightness, its noise should match the plate's. Then look at it
   zoomed in, with the viewer's exposure raised two or three stops, and
   play it: the element's grain should look like the plate's next to
   it, and move the same way.

## Common mistakes

- **Graining the whole comp**: the plate gets its grain twice. Grain
  only what's clean.
- **Measuring on detail**: a patch with texture, an edge or a gradient
  reads as huge, coarse grain. Find a flatter patch.
- **One strength for everything**: grain changes with brightness, so a
  setting that matches the shadows is too weak in the highlights, or
  the other way round. That's what `response` is for.
- **The same grain in every channel**: most cameras and film stocks
  have more grain in blue. Measure each channel.
- **Grain that doesn't move**: real grain is new on every frame
  (AddGrain's is). Held grain looks like dirt on the lens.
- **Graining before a blur or a transform**: they soften the grain
  you added. Add grain last, just before the merge.
- **Judging it on one still frame at normal exposure**: grain hides in
  stills and shows when the shot plays. Play it, and look with the
  exposure raised.

## Checking it

Numbers to measure (regions are `x0 y0 x1 y1` in pixels): `noise` and
`grain_size` with `measure_grain`, `mean` with `pixel_stats`. puke's
tests check the example comp against them. The patch at 100 100 is
clean green screen in the plate, and background in the comp.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Plate | 200 | 100 100 300 200 | G | noise | 0.0045 to 0.0057 | The plate's grain, on a clean patch of screen |
| Plate | 200 | 100 100 300 200 | G | grain_size | 0.6 to 1.1 | About a pixel wide |
| Background | 200 | 100 100 300 200 | G | noise | ≤ 0.0001 | The background as it comes: clean |
| Comp | 200 | 100 100 300 200 | G | noise | 0.0033 to 0.0045 | Grained: 0.0044 × (0.13 ÷ 0.18) ^ 0.4 ≈ 0.0039, a little less than on the brighter screen |
| Comp | 200 | 100 100 300 200 | G | grain_size | 0.6 to 1.1 | The same size as the plate's |
| Comp | 200 | 100 100 300 200 | B | noise | 0.0055 to 0.0078 | More in blue, as in the plate |
| Comp | 200 | 100 100 300 200 | G | mean | 0.129 to 0.131 | Grain adds no brightness on average |

By eye: raise the viewer's exposure two or three stops, zoom in on the
hair over the background, and play: the background's grain should be
indistinguishable from the actor's.

## Going further

- **Several elements**: each clean element gets its own AddGrain, or
  merge them first and grain them together (through their alpha).
- **Film**: bigger grain (2 to 3 pixels), stronger in blue, and a
  response nearer 1.
- **Regrain**: denoise the plate for clean keys or paint, then put its
  own grain back over the result (coming in puke: Denoise and regrain).
- **Finding a different seed**: two AddGrains with the same settings
  and seed make identical grain; give each element its own seed.
