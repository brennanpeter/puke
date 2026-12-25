---
title: Glow
summary: Make bright lights bloom into the air around them, the way a lens and a little haze spread light, by blurring only the brightest parts of the image and adding them back.
nodes: Grade, Blur, Merge
footage: 04_4a 200-223
---

# Glow

## What it is

A real lens never focuses light perfectly: some of it scatters into a
soft halo, and a hazy or smoky room scatters more. Bright things (lamps,
the sun, fire, screens) spread a glow onto everything around them; dim
things spread one too, but it's too faint to see. Adding glow makes
lights read as bright, sells CG lights and fire as real, and gives a
shot a softer, filmic look.

The trick is to glow only what's brighter than a threshold. puke's
pixels are scene-linear, so the brightness of real lights is kept: here
the desk lamp's shade is 1 to 3.6 and the bulbs on the wall reach 12,
while the wall is around 0.2. That makes the threshold easy to set.

## The graph

```
Plate ─┬────────────────────────────────────────────► Comp (B)
       └─► Highlights ─┬─► GlowTight ─► GlowLayers (B)
                       └─► GlowWide ──► GlowLayers (A)
                                            │
                                        GlowLevel ──► Comp (A)
```

- **Plate** (Read): the shot.
- **Highlights** (Grade): keeps only what's brighter than 1. `blackpoint`
  1 maps 1 to 0, `whitepoint` 2 maps 2 to 1, and the black clamp throws
  away everything below. Brighter lights stay brighter, so the bulbs
  glow more than the shade.
- **GlowTight** (Blur, 15 pixels): a tight halo hugging the light.
- **GlowWide** (Blur, 150 pixels): the wide, faint bloom.
- **GlowLayers** (Merge, `plus`): the two added together. Real glow
  falls off fast near the light and then slowly, which one blur can't
  do; two or three sizes can.
- **GlowLevel** (Grade, `multiply` 0.6): how strong the glow is, and its
  color if you tint it.
- **Comp** (Merge, `plus`, `bbox` B): the glow added to the plate. Light
  adds, so the operation is `plus`. `bbox` B keeps the plate's frame: the
  blurs make the glow bigger than the plate.

## Step by step

1. **Find the threshold.** Look at the plate's brightest areas with the
   viewer's pixel readout, or `pixel_stats` over a light and over a
   bright surface that shouldn't glow (a white shirt, a lit wall). The
   threshold goes between them; 1 is a good start for practical lights.
2. **Isolate the highlights**: a Grade with `blackpoint` at the
   threshold and `whitepoint` a little above it (its `channels` stay
   `rgb`). Look at it on its own: only the lights should be left, and
   the rest black.
3. **Blur it twice**: a small blur (1 to 2% of the frame width) and a
   big one (5 to 10 times bigger). Add them with Merge `plus`.
4. **Set the strength** with a Grade's `multiply`. Start low; glow is
   easy to overdo. Tint it here if the light has a color the plate's
   highlights lost (clipped highlights are white).
5. **Add it to the plate**: Merge `plus`, glow to A, plate to B, `bbox`
   B.
6. **Compare** with the plate, flipping between them: the lights
   should look brighter and the air around them softer, without the
   whole picture going hazy.

## Common mistakes

- **Merging with `screen`.** Screen is for images between 0 and 1; with
  scene-linear lights brighter than 1 it gives wrong, even negative,
  results. Light adds: use `plus`.
- **A threshold too low**: walls, faces and shirts glow, and the whole
  shot goes milky. Glow only what's actually emitting or reflecting a
  light source.
- **One big blur**: a flat, foggy blob with no core. Combine a tight and
  a wide blur.
- **A frame that grows**: Merge's `bbox` is the union of its inputs by
  default, so the blurred glow makes the comp bigger than the plate.
  Set `bbox` to B.
- **Glowing after a grade that clips**: if an earlier node clamps to 1,
  the bulbs and the shade end up the same brightness and glow the same.
  Glow from scene-linear values.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Highlights | 200 | 100 850 300 1000 | R | max | ≤ 0.001 | The dark desk front doesn't glow |
| Highlights | 200 | 540 480 700 640 | R | mean | ≥ 0.5 | The lamp shade is picked up |
| GlowLevel | 200 | 580 400 740 440 | R | mean | 0.01 to 0.05 | Just above the shade, a soft glow (the wall there is about 0.035) |
| GlowLevel | 200 | 1500 850 1700 1000 | R | max | ≤ 0.001 | Far from any light, no glow at all |
| Comp | 200 | 1500 850 1700 1000 | R | mean | 0.0155 to 0.0161 | There, the comp is the plate, unchanged |

By eye: flip between the plate and the comp. The lamp should look
brighter and warmer without any edge or blockiness in the halo.

## Going further

- **Only some lights**: multiply the highlights by a Roto (Merge `in`)
  to glow the lamp but not, say, a bright window.
- **Color**: tint GlowLevel (warmer for tungsten, cooler for daylight),
  or glow each layer in its own color.
- **Moving lights**: the glow follows by itself, since it's made from
  the plate on every frame.
- **CG lights**: glow the CG render's emissive pass before merging it,
  so the glow spreads over the plate too.
