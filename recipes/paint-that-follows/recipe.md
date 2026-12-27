---
title: Paint that follows skin
summary: Paint a mark on one frame (a scar on a face) and have it follow the skin through the shot as the head turns and tilts, with motion vectors, and pick up the shot's light by multiplying it in.
nodes: MotionVectors, VectorWarp, Roto, Constant, Merge
footage: 08_3a 380-427
---

# Paint that follows skin

## What it is

The actor turns his head and tilts it down over two seconds, and the
job is a scar on his forehead: drawn once, and staying on the same
patch of skin on every frame. Skin isn't flat or rigid. It bends round
the skull, the forehead wrinkles, and the head turns, so a Tracker
(which moves a patch) or a planar tracker (which follows a flat
surface) only gets close. The same job comes up as tattoos, wounds, a
logo on a shirt, dirt on a flag, or a cleanup patch on any of these.

Optical flow works out how every pixel moves from one frame to the
next. **MotionVectors** turns that into vectors: for each pixel, where
it goes on the next frame and where it was on the previous one.
**VectorWarp** takes an image made on one frame, the *reference
frame*, and moves it with those vectors to every other frame. Each
pixel of the scar goes wherever the skin under it goes, so it bends
with the skin.

## The graph

```
Plate ─┬──────────────────────────────────────────────► Comp (B, multiply)
       └─► Vectors ──────────┐ (vectors)
Scar ───────────────► Follow ─► Multiplier (A) ──────► Comp (A)
                    White ──► Multiplier (B)
```

- **Plate** (Read): the shot.
- **Vectors** (MotionVectors, `quality` medium): the plate's motion,
  as `forward.u/v` and `backward.u/v` channels.
- **Scar** (Roto, `output` rgba, `feather` 2): the scar, drawn on
  frame 404 in the color it multiplies the skin by: (0.55, 0.36, 0.34),
  a darker, redder skin tone.
- **Follow** (VectorWarp, `reference_frame` 404): the scar moved with
  the skin to every frame. On frame 404 it's the Roto as it is.
- **White** (Constant, white) and **Multiplier** (Merge, `over`): the
  scar over white. Everywhere but the scar the multiplier is 1.
- **Comp** (Merge, `multiply`): the plate times the multiplier.

## Step by step

1. **Pick the reference frame**: the frame you'll paint on. The vectors
   are followed one frame at a time out from it, and small errors add
   up with every frame (drift), so pick one near the middle of the
   shot, where what you're painting on is clear and front on. Here 404,
   the middle of 380 to 427.
2. **Make the vectors.** A MotionVectors on the plate. To see them, put
   a Shuffle after it with `red` from `forward.u`, `green` from
   `forward.v` and `blue` from 0 (type the channel names in), and view
   that with the viewer's exposure turned down: the vectors are in
   pixels, a few either way. The green screen should be near 0 (black),
   and the face should show smooth color where it moves, not speckle.
   Assistant: `pixel_stats` on the MotionVectors gives each channel's
   numbers.
3. **Paint on the reference frame.** Go to frame 404 and draw the scar
   with a Roto (`output` rgba). Draw it in the color you'll multiply the
   skin by, not the color you want to see (see step 5). A little
   `feather` (2 pixels here) stops its edges looking cut out.
4. **Make it follow.** A VectorWarp with the Roto in its src input and
   the MotionVectors in its vectors input. puke_gui sets its
   `reference_frame` to the frame you're on when you make it; set it to
   404 if you weren't there. Play the shot, or step to the first and
   last frames.
5. **Multiply it in.** As the actor tilts his head down, his forehead
   leaves the key light and gets a fifth darker. A scar laid *over* the
   skin keeps frame 404's brightness and starts to glow. A scar that
   *multiplies* the skin gets darker with it: put the warped scar over
   white (Multiplier) and multiply the plate by that (Comp). It works
   for anything that darkens or tints the skin (scars, bruises, dirt,
   tattoos).
6. **Check it sticks**: step through, and look at the scar against the
   wrinkles and pores right round it, not at the frame. A Tracker on the
   same spot is a good second opinion (see Checking it).

## Common mistakes

- **Painting on the first frame of a long shot.** The scar drifts more
  with every frame it's followed, so it's worst at the far end. From the
  middle there's half as far to go each way. Here it's within half a
  pixel for 12 frames each way, and 2 pixels at the ends.
- **Laying the paint over the plate.** It looks right on the reference
  frame and wrong everywhere the light changes. Multiply (to darken) or
  screen (to lighten), so the plate's light comes through.
- **Painting where something passes in front.** VectorWarp doesn't know
  about things that are hidden on the way: if a hand passes over the
  forehead, the paint gets dragged by the hand. Use a Roto to hold the
  paint out where the hand is, or paint again after it.
- **Painting on hair, or on the edge of the head.** Flow is surest on
  textured surfaces that move together. Hair moves on its own, and at
  the edge of the face the background is moving differently right next
  to it.
- **Plates that are noisy or soft.** Flow follows detail; heavy grain
  makes vectors jitter. Work out the vectors on a denoised plate (see
  "Denoise and regrain") and keep comping on the original.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them. The scar's
middle is at (866, 222) on frame 404. A Tracker on that spot of skin
(`pattern` 51) puts it at (801, 265) on frame 380 and (838, 235) on
frame 427.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Follow | 404 | 861 217 872 226 | A | mean | ≥ 0.9 | The scar, where it was painted on the reference frame |
| Follow | 380 | 797 261 807 270 | A | mean | ≥ 0.8 | On frame 380 it has moved with the skin to where the Tracker says that skin is |
| Follow | 427 | 833 230 844 240 | A | mean | ≥ 0.75 | ... and on frame 427 too |
| Follow | 380 | 856 212 877 232 | A | max | ≤ 0.05 | It isn't left behind where it was painted |
| Comp | 404 | 863 219 869 224 | G | mean | 0.10 to 0.12 | The skin (0.30 in the plate) times the scar's 0.36 |
| Comp | 427 | 835 232 841 237 | G | mean | 0.075 to 0.095 | Darker on 427 because the skin is (0.24): multiplying follows the light |
| Comp | 404 | 100 100 300 300 | G | mean | 0.2930 to 0.2936 | Away from the scar, the comp is the plate |

By eye: play the shot and watch the scar against the wrinkles next to
it. It shouldn't slide or swim over the skin, and it should get darker
as the face does.

## Going further

- **Long shots, or drift you can see**: paint on a second reference
  frame near the far end, warp that one too, and dissolve from one
  warp to the other in the middle (a Merge with a keyed `mix`).
- **Lightening** (a highlight, a glint of sweat): screen instead of
  multiply.
- **Cleanup**: warp a clean patch of skin (a Roto-masked copy of the
  plate from the reference frame) over a blemish, so the fix follows
  the skin. Grade it to match on frames where the light differs.
- **Rigid things** (a sign, a screen, a phone) are better done with the
  Tracker or PlanarTracker and a CornerPin ("Screen replacement in
  perspective"): exact, with no drift.
- **Speed**: each frame's vectors take about a third of a second at HD,
  and following them from the reference frame needs every frame in
  between. puke_gui keeps what it has worked out, so the second time
  through is quick. Lower `quality` to fast while you set things up.
