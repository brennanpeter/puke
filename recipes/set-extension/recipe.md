---
title: Set extension with Blender
summary: Put CG into a filmed set with Blender for the 3D and puke for the comp, so the CG casts shadows on the real set, picks up its colors, and the plate keeps every pixel of its own.
nodes: Read, Shuffle, Merge, Blur
footage: 04_4a 200-223
---

# Set extension with Blender

## What it is

Adding CG to a filmed set (a creature on a table, a new building down
the street, extra floors on a house) needs more than the CG laid over
the plate. The CG has to cast shadows on the real set, bounce its color
onto it, and pick up the set's colors in its own reflections, or it
floats.

The 3D part happens in Blender, on rough geometry of the set (the
"set": a ground plane, a table top, a few boxes for walls) lined up with
the plate through the shot's camera. Every set object is a Cycles
**shadow catcher**: the camera sees through it, but it occludes CG
behind it, catches the CG's shadows and bounce, and (with the plate
projected onto it) lights the CG with the set's real colors.
`tools/blender/puke_set_extension.py` sets that up in one click.

Blender then renders, per frame, one EXR with two things in it:

- **the CG** (R, G, B, A): on its own, over transparency, cut off where
  the set is in front of it;
- **the light ratio** (`Shadow Catcher.R`, `.G`, `.B`): how the CG
  changes the light on the set. 1 where it changes nothing, below 1 in
  its shadows, above 1 where it bounces or glows light onto the set.

In puke, the plate times the light ratio is the set with the CG's
shadows and bounce on it, and the CG goes over that. The plate itself
is never re-rendered: its sharpness and grain stay exactly as filmed,
and away from the CG it comes through untouched.

The example puts a glazed Suzanne and a chrome ball on the open book in
front of the man at the desk. The shot is locked off, so one frame of
CG serves the whole shot.

## The graph

```
CG (Read cg.exr) ─┬─► LightRatio (Shuffle) ─┐ (A)
                  │                          ▼
Plate (Read) ─────┼────────────────────► Relight (Merge multiply) ─► Comp (Merge over) (B)
                  └─► Soften (Blur) ──────────────────────────────────► Comp (A)
```

- **Plate** (Read): the shot.
- **CG** (Read): `cg.exr`, rendered by `blender_scene.py` in this
  folder. puke reads Blender's multilayer EXRs with the Combined pass as
  R, G, B and A, and the other passes by name.
- **LightRatio** (Shuffle): `Shadow Catcher.R`, `.G` and `.B` into R, G
  and B, alpha 1.
- **Relight** (Merge, `multiply`, the plate in B, the ratio in A): the
  set with the CG's shadows (here down to 0.41 of the light to
  Suzanne's right) and its warm bounce.
- **Soften** (Blur, `size` 1.5): the plate is a touch soft; CG straight
  from Blender is sharper than anything the lens saw.
- **Comp** (Merge, `over`): the CG over the relit set.

## Step by step

In Blender:

1. **The camera**: a solved camera for a moving shot (Blender's Movie
   Clip editor tracks and solves), or for a locked-off one, a camera
   lined up by eye. Set the frame size to the plate's.
2. **The set**: rough geometry for the surfaces the CG touches, casts
   shadows on, or is seen behind, in a collection of its own. Line it up
   with the plate in the camera view. Only where the CG's shadows and
   bounce land needs to be right; the rest can be missing.
3. **The CG**, standing on the set.
4. **The lighting**: match the plate's. Best is an HDRI taken where it
   was filmed in the World, turned so its sun or windows line up. With
   an Insta360, shoot brackets in RAW (DNG) from a tripod, then in puke:
   a Read of each DNG into an HDRMerge, then Stitch360 (calibration: one
   of the DNGs; vignetting on), written as an EXR. Under mains-powered
   lights, keep exposures to 1/120 s or longer where you can: shorter
   ones catch the lights flickering (HDRMerge evens that out, but less
   noise is better). Without one, place lights where the
   plate's are, and look at real objects in the plate: which side is lit,
   which way shadows fall, how soft they are. Here the mugs are lit from
   the left and front left, by the desk lamp and a soft warm key.
5. **Set Up for puke** (Render Properties > puke Set Extension): pick
   the set collection and the plate, and press it. It makes the set
   shadow catchers showing the plate, puts the plate behind the camera
   view, and sets Cycles, a transparent film, the Shadow Catcher pass
   and multilayer EXR output.
6. **De-light Set** (the button below it), for shiny CG or CG close to
   the set: it renders the set's light alone (twice, quickly, on every
   frame) and shows the set's own colour on it, the plate divided by its
   light, instead of the plate. The plate is already lit, so without it
   CG reflecting the set, or lit by light bouncing off it, sees the set's
   light twice. Do it again after changing the lights or the set. (The
   recipe's shot is locked off, so its script does one frame.)
7. **Match brightness**: render a frame and compare the CG with
   something in the plate of a similar color under the same light (here
   the book's pages, 0.55 in red, against Suzanne's 0.51). Change the
   lights' strength, not the comp, until they agree (and De-light Set
   again).
8. **Render** the animation (or one frame, if nothing moves).

In puke:

9. **Read** the render and the plate.
10. **Shuffle** the Shadow Catcher pass into RGB, and **Merge** it with
   the plate in `multiply`.
11. **Merge** the CG `over` that, after matching the plate's focus
    (Blur), grain (see "Matching the plate's grain") and lens distortion
    (LensDistortion, if the plate has it), in that order.

## Common mistakes

- **Shadows that fall the wrong way, or are too hard or too soft.**
  Look at shadows the plate already has, near where the CG stands, and
  match their direction and softness. A big soft light makes soft
  shadows; a small or far one, hard ones.
- **CG brighter or darker than the set**: match it in Blender, with the
  lights, against something real in the plate (step 6). Grading the CG
  in puke afterwards leaves its bounce and shadows at the wrong strength.
- **A set that doesn't line up**: shadows slide or float off the
  surface they should lie on, and CG pokes through things. Check the set
  over the plate in the camera view, on several frames of a moving shot.
- **A set that's too small**: a shadow stops in a straight line where
  the geometry ends. Make the set reach as far as the shadows do.
- **Grading the ratio**: it's a ratio of light, not a picture; it only
  multiplies the plate. Change the lighting in Blender instead.
- **Rendering the set's own materials**: Set Up for puke replaces the
  set objects' materials with the plate (De-light Set, with the plate
  divided by its light). Keep the set as proxy geometry
  only, not the CG.
- **Blender's view transform**: it doesn't matter for EXRs (they're
  scene-linear whatever the view), but compare CG and plate in puke, or
  in Blender with the same view transform as puke's viewer.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them. 960 805 is
the page just right of Suzanne, in her shadow; 1095 819 is in the ball's.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| LightRatio | 200 | 100 100 300 300 | G | mean | 0.998 to 1.002 | Away from the CG the light doesn't change |
| Comp | 200 | 100 100 300 300 | G | mean | 0.1340 to 0.1356 | so the plate there is exactly as filmed (0.1348) |
| LightRatio | 200 | 960 805 1000 813 | G | mean | 0.35 to 0.47 | Suzanne's shadow on the page: 0.41 of the light |
| Relight | 200 | 960 805 1000 813 | G | mean | 0.07 to 0.10 | The page darkened from 0.179 to 0.085 |
| LightRatio | 200 | 1095 819 1135 826 | G | mean | 0.20 to 0.33 | The ball's shadow, nearer it and darker (0.26) |
| CG | 200 | 900 760 1150 840 | A | max | ≥ 0.99 | The CG is solid where it's in front of everything |
| CG | 200 | 925 775 955 805 | R | mean | 0.55 to 0.75 | Suzanne's glaze, lit like the pages beside her (0.55) |
| CG | 200 | 1060 785 1110 825 | B | mean | 0.30 to 0.45 | The chrome ball reflects the warm room: its blue (0.38) is well below its red (0.61) |

By eye: view Relight and Plate in turn, zoomed in on the book: only the
shadows should change. Then the Comp: Suzanne and the ball should sit
on the pages, not float above them.

## Going further

- **Moving shots**: export Blender's solved camera to puke too
  (`tools/blender/puke_export_camera.py`) for Cards, or the other way
  round; render every frame, and either turn Blender's motion blur on,
  or leave it off and blur the CG in puke: VectorBlur with the CG's Read
  in both inputs (Set Up for puke turns on the Vector pass it reads).
  Blurring in puke is quicker to change (the shutter is a parameter), but
  the shadows in the light ratio stay sharp: for fast movement, use
  Blender's motion blur.
- **Building more of the set**: a CG wall or floor that replaces part
  of the plate is CG like any other; it goes in the CG collection, not
  the set.
- **Changing it while you comp**: open the scene the script made
  (`blender -b -P recipes/set-extension/blender_scene.py -- --save
  desk.blend`), move things, and render again: puke_gui shows the new
  render by itself.
- **Glowing CG**: an emissive object lights the set too, and the ratio
  carries that light (above 1) onto the plate.
