---
title: Retime and speed ramp
summary: Slow a shot down or speed it up, at a constant speed or ramping smoothly from normal speed into slow motion, and choose between holding frames, blending them, or following their motion.
nodes: Retime, MotionVectors, VectorBlur
footage: 01_1a 300-335
---

# Retime and speed ramp

## What it is

A retime changes which moment of the plate each frame of the comp
shows. At half speed, every comp frame moves the plate on by half a
frame; a speed ramp changes the speed during the shot, here from normal
speed into slow motion as the boat crosses the frame.

The plate only has whole frames, so slow motion needs pictures between
them. Retime makes them one of three ways (`filter`):

- **nearest**: shows the closest whole frame. Each picture is crisp, but
  frames repeat, so movement stutters.
- **blend**: mixes the two frames either side, by how close each is.
  Movement looks smoother, but fast-moving things show twice, faintly
  (ghosting).

- **motion**: follows the movement. A MotionVectors on the plate
  measures where every pixel goes between frames, and Retime moves both
  frames part of the way along it before mixing them, so things land
  where they'd be in between instead of showing twice. It's the
  smoothest, but where the vectors are wrong it can tear or smear:
  around things coming out from behind others, and on fast, blurry
  movement.

Even motion can't take away the motion blur the camera recorded, which
looks too long in slow motion. For slow motion that's perfect, shoot at
a high frame rate.

Fast motion has the opposite problem: each frame keeps the short blur
of the original shutter, but things now move twice as far between
frames, so movement strobes. VectorBlur adds the blur a camera would
have recorded at the new speed, along the motion vectors.

## The graph

```
Plate ─┬─► SpeedRamp   (frame mode, keyed: the ramp)
       ├─► HalfSpeed   (speed mode, 0.5: for comparison)
       ├─► Vectors ─┐  (MotionVectors)
       ├────────────┼─► SmoothHalf   (speed 0.5, filter motion)
       └────────────┴─► ShutterBlur ─► DoubleSpeed   (blur, then speed 2)
```

- **Plate** (Read): frames 300 to 335 of the shot.
- **SpeedRamp** (Retime, `mode` frame): `frame` is the plate's frame to
  show on each comp frame, keyed: 300 on frame 300 and 312 on frame 312
  (normal speed, linear), then 324 on frame 347, smooth. The curve's
  slope is the speed: 1 at first, easing down to almost 0 by the end,
  using only 12 frames of plate for the last 35 frames of comp.
- **HalfSpeed** (Retime, `mode` speed, `speed` 0.5): the simple case. It
  counts from the project's first frame (300): comp frame 302 shows
  plate frame 301, comp frame 301 shows 300.5 (a blend).
- **Vectors** (MotionVectors): the plate's motion, frame to frame.
- **SmoothHalf** (Retime): HalfSpeed again, with `filter` motion and the
  Vectors in its second input. Compare comp frame 301 in both: the
  water's ripples and highlights are doubled in HalfSpeed and crisp in
  SmoothHalf.
- **ShutterBlur** (VectorBlur, `shutter` 1, with the Vectors in its
  second input): the plate blurred as if the shutter had been open for a
  whole frame. At double speed one plate frame is half a comp frame, the
  usual 180° shutter.
- **DoubleSpeed** (Retime, `mode` speed, `speed` 2, `filter` nearest):
  the blurred plate at double speed. Compare comp frame 305 with the
  Plate's frame 310 (the same moment): the water is streaked along the
  camera's pan instead of crisp.

## Step by step

1. **Decide the timing** first: which plate frames the moment needs,
   and how long it should last in the comp. Slow motion uses up plate
   slowly, but a ramp to slow motion needs enough plate for the
   normal-speed part too.
2. **Constant speed**: Retime with `mode` speed and `speed` (0.5 for
   half speed, 2 for double, negative to play backwards). Speeds count
   from the project's first frame, so set the project's frame range to
   start where the retime should.
3. **A ramp**: `mode` frame, then key `frame` on the comp frames where
   the speed changes. Keys at normal speed show the same frame number
   (frame 312 shows 312); later keys show less plate per comp frame.
   Linear keys give a constant speed between them; smooth keys ease
   from one speed to the next. Check the curve in the curve editor: its
   slope is the speed, and it must never go backwards unless you want
   the shot to.
4. **Choose the filter**: play it with `blend`, then `nearest`, then
   `motion` (connect a MotionVectors on the same Read to Retime's second
   input first). Motion is usually best; check it for tearing at the
   edges of moving things. Blend suits soft, continuous movement that
   motion can't follow (smoke, steam); nearest suits sharp, fast action,
   where a double image looks worse than a stutter. You can also key a
   ramp to land on whole frames where the action matters.
5. **For fast motion, add blur**: VectorBlur before the Retime, on the
   plate with its MotionVectors, `shutter` = speed × 0.5 (180° at the new
   speed: 1 for double speed, 1.5 for triple). Blur before the retime,
   so the vectors measure the plate's own frames.
6. **Make the comp's frame range** match the new length (here 300 to
   347: 48 frames from 36 frames of plate).

## Common mistakes

- **Running out of plate.** Past the Read's last frame, Read holds that
  frame (`outside`), so the shot freezes. Check the last comp frame's
  `frame` value is inside the plate.
- **A speed that starts in the wrong place**: speed mode counts from
  the project's first frame, not the plate's. If they differ, the
  retime is offset.
- **A ramp that goes backwards**: smooth keys can overshoot between
  keys that are close in value. Look at the curve; use linear keys
  where it must not.
- **Expecting crisp slow motion from a blend.** Blends ghost on fast
  movement, and slowed footage keeps its original motion blur, which
  looks too long at slow speed. Pick footage that suits it, or nearest.
- **Vectors of the wrong image**: the MotionVectors must be on the same
  image as Retime's (or VectorBlur's) first input, before the retime. Vectors of the
  retimed image measure the wrong frames.
- **Retiming after other work**: put the Retime early, right after the
  Read, so everything downstream (keys, tracks, rotos) is made on the
  retimed shot. A track made before the retime won't line up after it.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels), and `noise` with `measure_grain` (here it measures fine
detail, not grain). puke's tests check the example comp against them.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| SpeedRamp | 306 | 200 300 800 700 | R | max | 0.590 to 0.592 | At normal speed, frame 306 is the plate's frame 306 (its max is 0.5911) |
| SpeedRamp | 347 | 200 300 800 700 | R | max | 3.810 to 3.812 | The last frame is the plate's frame 324 (its max is 3.8111) |
| HalfSpeed | 302 | 200 300 800 700 | R | max | 0.983 to 0.984 | At half speed, frame 302 is the plate's whole frame 301 |
| HalfSpeed | 301 | 200 300 800 700 | R | mean | 0.1490 to 0.1499 | Frame 301 is halfway between plate frames 300 and 301: their means are 0.1516 and 0.1473 |
| HalfSpeed | 301 | 200 300 800 700 | R | max | ≤ 0.6 | Blending lowers the brightest points (0.80 and 0.98 in the two frames), where they don't line up: that's the ghosting |
| SmoothHalf | 301 | 200 300 800 700 | R | max | ≥ 0.8 | Following the motion, the bright points line up and stay bright (0.887): no ghosting |
| SmoothHalf | 301 | 200 300 800 700 | R | mean | 0.1490 to 0.1499 | Moving the frames doesn't change the overall level: it's between the two frames' 0.1516 and 0.1473 |
| SmoothHalf | 302 | 200 300 800 700 | R | max | 0.983 to 0.984 | On a whole frame it's that frame, like HalfSpeed |
| DoubleSpeed | 305 | 200 300 800 700 | R | max | ≤ 0.7 | The plate's frame 310, blurred: its brightest highlight (0.906) is smeared out (0.605) |
| DoubleSpeed | 305 | 200 300 800 700 | R | noise | ≤ 0.026 | Fine detail smoothed along the motion (0.0227; 0.0309 in the plate) |
| DoubleSpeed | 305 | 200 300 800 700 | R | mean | 0.106 to 0.108 | Without changing the overall level (the plate's 0.1069) |

By eye: play SpeedRamp at full speed. The boat should glide into slow
motion without a jolt where the speed starts to change.

## Going further

- **Freeze frames**: two keys with the same `frame` value hold that
  frame (or use FrameHold for a whole shot).
- **Reverse**: `speed` -1, or `frame` keys going down.
- **Smoother slow motion**: FrameBlend after a nearest retime softens
  the stutter, at the cost of more blur.
- **Faster renders**: MotionVectors is the slow part. Its `quality`
  fast is fine for gentle movement; set fine for detail that moves a
  lot.
