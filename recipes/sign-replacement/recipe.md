---
title: Sign replacement with a tracked patch
summary: Put a new sign over an old one in a moving shot, by tracking the old sign, building the new one in place, and match-moving it, with the plate's light, focus and motion blur.
nodes: Tracker, Constant, Roto, Grade, Blur, TimeBlur, Merge
footage: 01_1a 1488-1511
---

# Sign replacement with a tracked patch

## What it is

The camera pans past a canal wall with a red and white sign on it. The
job is to replace it with a different sign (here a blue one-way sign),
which has to stay stuck to the wall as the camera moves, and look as if
it was filmed: same light, same focus, same motion blur.

The same method covers any patch on a surface that moves with the
camera: a logo to hide, a poster or screen to replace, a crack to paint
out. One tracked point handles movement across the frame (a pan, a
dolly past a wall); signs that turn, grow or tilt in perspective need
four points and a CornerPin.

## The graph

```
Plate ─┬──────────────────────────────────────────────► Comp (B)
       └─► PlateTrack (tracks the old sign; mode none)

Blank ─► SignBorder ─► SignBlue ─► SignArrow ─► MatchLight ─► Defocus
                                                                │
           SignMatchMove (PlateTrack's keys; mode match-move) ◄─┘
                 │
            MotionBlur ──► Comp (A)
```

- **Plate** (Read): the shot.
- **PlateTrack** (Tracker): follows the old sign through the shot,
  keying `track` on every frame. Its `mode` stays `none`: it's only
  there to measure.
- **Blank** (Constant, transparent): an empty frame to draw the sign on.
- **SignBorder**, **SignBlue**, **SignArrow** (Roto, `output` rgba):
  the new sign, drawn where the old sign is on the reference frame
  (1488), each shape over the one before. Colors are the paint's
  colors, between 0 and 1: white 0.9, blue `[0.03, 0.07, 0.25]`.
- **MatchLight** (Grade, `multiply` 1.4): lights the sign like the
  wall. The old sign's white measures 1.27 in the plate, and the new
  sign's white is 0.9, so 1.27 / 0.9 ≈ 1.4.
- **Defocus** (Blur, 36 pixels): the wall is out of focus, so the sign
  must be too. Matched by eye against the old sign's edges.
- **SignMatchMove** (Tracker, `mode` match-move, `reference_frame`
  1488): the same track as PlateTrack, moving the sign with the wall.
  On frame 1488 the sign stays where it was drawn; on every other
  frame it moves by how far the track moved since.
- **MotionBlur** (TimeBlur, `shutter` 0.5): the camera moves 9 to 15
  pixels a frame, so the plate is smeared sideways; the sign moving with
  the track gets the same smear. 0.5 frames is a 180° shutter, the usual
  for film.
- **Comp** (Merge, `over`): the sign over the plate.

## Step by step

1. **Pick the reference frame**, where you'll draw the new sign. The
   first frame is simplest; a frame where the old sign is clearest and
   largest is better for drawing.
2. **Track the old sign.** A Tracker on the plate, its `track` on the
   sign's middle on the reference frame. The sign is soft, so a big
   pattern (81 pixels) sees its whole shape. The search square must
   allow for the biggest move between two frames on each side: here
   up to 15 pixels, so 161 is plenty. Track to the end (and back to the
   start, if the reference frame isn't the first). Assistant: `track`,
   and check `worst_score` (here 0.999) and that it didn't stop.
3. **Check the track** before building on it: set the Tracker's `mode`
   to `stabilize` and play: the old sign should sit dead still. Set it
   back to `none`.
4. **Build the new sign** on a transparent Constant, with Roto shapes
   (`output` rgba), on the reference frame, covering the old sign
   completely with some room around it.
5. **Match the light.** Measure the brightest white in the plate's sign
   (`pixel_stats`), and multiply the new sign so its white matches. Do
   the same for a dark if the plate has one.
6. **Match the focus.** Blur the sign until its edges look like the old
   sign's and the wall's. Flip between the two on the same frame.
7. **Match-move it.** A second Tracker with the same track, connected
   to the sign, `mode` match-move, `reference_frame` the frame you drew
   on. In the GUI: copy PlateTrack and paste it (the copy keeps the
   track's keys), connect the copy to the sign. Assistant: create a
   second Tracker on the plate, track it the same way, then connect it
   to the sign.
8. **Add motion blur**: TimeBlur after the match-move, `shutter` 0.5
   (or what the camera used).
9. **Merge it over the plate**, and play the whole shot.

## Common mistakes

- **The wrong reference frame.** Tracker's `reference_frame` defaults
  to 1; if the sign was drawn on another frame, it jumps away. Set it
  to the frame you drew on.
- **A search square too small** for a fast pan: the track jumps or
  stops. It needs the pattern plus the largest move, on each side.
- **A sharp sign on a soft wall**: the first thing anyone notices.
  Match the blur.
- **A sign straight from 0 to 1 colors**: pure white at 1 glows next to
  the plate's white at 1.27, or looks gray next to it. Measure and
  match.
- **No motion blur**: the plate smears and the sign doesn't, so it
  seems to slide. Add TimeBlur after the match-move.
- **Part of the old sign peeking out** behind the new one on some
  frames, as blur spreads it. Make the new sign bigger, or paint the old
  one out first.
- **Using one Tracker for both**: then the track can't be checked or
  redone without disturbing the sign. Keep the measuring Tracker
  separate.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them. On frame
1511 the wall has moved about 277 pixels left of where it was on frame
1488.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Comp | 1488 | 717 645 857 660 | B | mean | ≥ 0.3 | The new sign's blue is where the old sign was, on the reference frame |
| Comp | 1511 | 440 645 580 660 | B | mean | ≥ 0.3 | ... and on the last frame, it has moved with the wall |
| Comp | 1511 | 440 645 580 660 | R | max | ≤ 0.3 | The old sign's red and white is covered (the plate there is up to 1.65) |
| Comp | 1511 | 448 682 528 690 | R | mean | 0.8 to 1.2 | The arrow's white matches the plate's white |
| Comp | 1511 | 720 650 850 740 | R | max | ≤ 0.3 | Nothing is left behind where the sign was on frame 1488 |
| Comp | 1500 | 1300 100 1500 300 | G | mean | 0.2665 to 0.2673 | Away from the sign, the comp is the plate |

By eye: play the shot. The sign shouldn't slide or jitter against the
bricks, and its edges should be as soft and as smeared as the wall's.

## Going further

- **Paint out instead**: to remove a sign rather than replace it, use a
  patch of clean wall from beside it (a Transform of the plate, cropped
  with a Roto) instead of a drawn sign, match-moved the same way.
- **Grain**: a drawn sign is clean; real footage has grain. On a soft,
  bright plate like this one it barely shows, but on a darker or sharper
  one it does: add AddGrain before the merge (see "Matching the plate's
  grain").
- **Light that changes** during the shot (clouds, a passing shadow):
  key MatchLight's multiply.
- **Signs in perspective**: track four points on the sign with one
  Tracker (`points` 4), and make a CornerPin from it (the viewer's
  CornerPin button, or the assistant's `make_corner_pin`). See "Screen
  replacement in perspective".
