---
title: Motion blur on an animated element
summary: Give an element you animate in the comp (here a drone flying past) the same motion blur a real camera would have given it, so it moves like part of the shot instead of strobing.
nodes: Constant, Roto, Transform, TimeBlur, Merge
footage: 01_1a 796-819
---

# Motion blur on an animated element

## What it is

A film camera's shutter stays open for part of each frame, usually half
of it (a 180° shutter), so anything moving smears along its path while
it's open. Everything that moves in the plate has that smear. An element
you animate in the comp doesn't: on each frame it's drawn sharp where
it is at that instant, so it seems to jump from frame to frame
(strobing), and looks pasted on.

TimeBlur fixes that: it renders its input at several moments across the
shutter and averages them, so anything animated upstream (a Transform's
keys, a Tracker's match-move, an animated Roto) smears along its real
path, curves included.

Here a small drone, drawn with Roto shapes, flies across the shot at
about 60 pixels a frame.

## The graph

```
Plate ──────────────────────────────────────────────────► Comp (B)
Blank ─► DroneArms ─► DroneBody ─► DroneRotors ─► Fly ─► MotionBlur ─► Comp (A)
```

- **Plate** (Read): the shot; the camera is still.
- **Blank** (Constant, transparent): an empty frame to draw on.
- **DroneArms**, **DroneBody**, **DroneRotors** (Roto, `output` rgba):
  the drone, drawn once, in the middle of the frame. The rotors are
  half see-through, as spinning blades are. Dark colors, but not black:
  it's lit by a bright overcast sky.
- **Fly** (Transform): moves the drone across the frame. `translate` is
  keyed on the first and last frames, linear, so it flies at a steady
  speed; `scale` 1.5 sizes it for the shot. `filter` is `bilinear`:
  `cubic` rings on hard edges.
- **MotionBlur** (TimeBlur, `shutter` 0.5, `samples` 24): the drone
  smeared along its path over half a frame.
- **Comp** (Merge, `over`): the drone over the plate.

## Step by step

1. **Build the element** and animate it: here a Transform with keys on
   the first and last frames. Animate first, blur last: TimeBlur must
   come after everything that moves the element.
2. **Find the plate's shutter.** Most film and digital cinema is shot
   at 180°, a shutter of 0.5 frames. To check, find something moving in
   the plate (a car, a hand, a passing boat): measure how far it moves
   from one frame to the next, and how long its smear is on one frame.
   The shutter is smear ÷ movement: 10 pixels of smear for 20 pixels of
   movement is 0.5.
3. **Add TimeBlur** after the last moving node, with that `shutter`.
   `shutter_offset` `centred` is the usual, and lines the smear up with
   where the element is keyed on each frame.
4. **Set the samples.** TimeBlur averages that many copies across the
   shutter, so the step between copies is (movement per frame ×
   shutter) ÷ samples. Keep it under about 2 pixels: here 60 × 0.5 ÷ 24
   ≈ 1.3. Too few and the smear breaks into a row of ghosts.
5. **Merge over the plate**, and play it at speed: the drone should
   move as smoothly as everything in the plate.

## Common mistakes

- **TimeBlur before the animation** (between the Rotos and the
  Transform): nothing upstream of it moves, so there's nothing to blur.
  It goes after the last moving node.
- **Too few samples** for fast movement: a stack of see-through copies
  instead of a smear. Raise `samples` until it's smooth (it costs
  render time: each sample renders the element again).
- **Guessing the shutter**: a smear twice as long as the plate's looks
  as wrong as none. Measure it once per shot.
- **Blurring the element with a Blur**: that blurs in every direction
  and doesn't follow curves or turns. Motion blur goes along the
  motion.
- **The cubic filter on hard-edged shapes**: Transform's `cubic`
  overshoots at sharp edges, so alpha goes below 0 and above 1, which
  shows as dark or bright fringes once merged. Use `bilinear` for
  shapes, or give them a little feather.
- **Easing that wasn't meant**: smooth keys slow the element down at
  the ends. Use linear keys for a steady fly-by.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them. On frame
808, the drone's middle is at about (990, 203).

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Fly | 808 | 880 180 1100 215 | A | min | ≥ 0 | No ringing below 0 from the filter |
| Fly | 808 | 880 180 1100 215 | A | max | ≤ 1 | ... nor above 1 |
| Fly | 808 | 1086 180 1096 210 | A | max | ≤ 0.001 | Sharp, the drone ends before here |
| MotionBlur | 808 | 1086 180 1096 210 | A | max | ≥ 0.1 | Blurred, it smears ahead along its path |
| MotionBlur | 808 | 880 180 1100 215 | A | mean | 0.3 to 0.36 | Motion blur spreads the drone out without adding or losing any (sharp, the mean is 0.33) |
| Comp | 808 | 600 30 700 100 | R | mean | 4.96 to 4.98 | The sky away from the drone is the plate, unchanged |

By eye: play the shot at full speed next to something moving in the
plate. Step through frames too: the smear should be one smooth streak,
not copies.

## Going further

- **Tracked elements**: a sign or patch match-moved with a Tracker gets
  motion blur the same way, from the camera's movement (see the sign
  replacement recipe).
- **Spinning rotors**: rotate the rotor shapes fast with their own
  Transform, before TimeBlur, and they blur into disks by themselves.
- **Depth**: something far away is hazier than something near: lift
  its darks toward the sky's color (on the unpremultiplied element) so
  it sits in the air.
- **Speed**: rendering the element many times is slow for heavy
  graphs; keep TimeBlur's input small (crop it), or use fewer samples
  while working and more for the final render.
- **Things you can't render between frames**: footage, or a CG render
  made without motion blur, has only whole frames, so TimeBlur can't
  blur it. Use VectorBlur with a MotionVectors of it instead (see "Retime
  and speed ramp"); it's faster, but less exact round the edges of
  moving things.
