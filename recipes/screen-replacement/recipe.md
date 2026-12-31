---
title: Screen replacement in perspective
summary: Put a picture on a screen or sign the camera sees at an angle, by tracking four markers on it and pinning the picture to them with CornerPins, with the plate's focus.
nodes: Tracker, CornerPin, Constant, Roto, Blur, Merge
footage: 08_3a 380-427
---

# Screen replacement in perspective

## What it is

An actor leans over a prop: a box with a green panel on its front and
four pieces of tape stuck to the panel. On set it's a blank; in the
film it's a screen. The job is to put the screen's picture on the
panel, so that it stays on it as the camera pushes in and the panel
grows, shifts and turns in perspective, and goes as soft as the panel
does as it drifts out of focus.

One tracked point (the "Sign replacement" recipe) only moves a patch
across the frame. A surface seen at an angle also changes shape: the
near side bigger than the far side, the corners moving by different
amounts. Four points on the surface pin all of that down. The Tracker
follows four markers, and a CornerPin warps the picture so that those
four points land where the markers are, frame by frame.

The same method covers a sign on a passing wall, a poster, a phone, a
laptop: anything flat with four features you can track.

## The graph

```
Plate ─┬──────────────────────────────────────────────────► Comp (B)
       └─► PanelTrack (4 points, on the tape; mode none)
                 │ (the CornerPin button)
                 ▼
Screen ─► Header ─► Chart ─► ScreenPlace ─► ScreenTrack ─► Defocus ─► Comp (A)
```

- **Plate** (Read): the shot.
- **PanelTrack** (Tracker, `points` 4, `pattern` every frame): follows
  the four pieces of tape, keying `track` to `track4` on every frame.
  Its `mode` stays `none`: it's only there to measure.
- **Screen** (Constant, `format` custom, 800 × 500): the screen's
  picture, its own small image, dark blue-black like a screen showing
  black. **Header** and **Chart** (Roto, `output` rgba) draw a cyan bar
  and an amber bar chart on it. In a real job this would be a Read of
  the graphic the client sent.
- **ScreenPlace** (CornerPin): puts the picture on the panel on the
  reference frame (380). Its `from` corners are the picture's own
  corners, and its `to` corners are where the screen's corners are on
  the panel, dragged into place by eye.
- **ScreenTrack** (CornerPin, made from PanelTrack): moves the placed
  picture with the panel. Its `from` points are the four tracks on
  frame 380 and its `to` points are the tracks, keyed on every frame,
  so on frame 380 it changes nothing, and on every other frame it warps
  the picture exactly as the panel has moved since.
- **Defocus** (Blur, `size` keyed 18 on frame 380 to 30 on 427): the
  camera's focus stays behind as it pushes in, so the panel gets softer
  through the shot. The screen must too.
- **Comp** (Merge, `over`): the screen over the plate.

## Step by step

1. **Pick the reference frame**: the frame you'll place the screen on,
   where the markers are clear. Here the first, 380.
2. **Track the markers.** A Tracker on the plate, `points` 4, on the
   reference frame, `reference_frame` set to it. Put each track on a
   piece of tape: 1 left, 2 top right, 3 bottom right, 4 the middle one.
   They don't have to be at the screen's corners or make any shape;
   they just have to be on the panel, and no three of them in a line.
   The tape is about 70 pixels across, so an 81 pixel pattern sees all
   of it; the tape moves up to 6 pixels a frame, so a 161 pixel
   search square is plenty. Track to the end (and back to the start, if
   the reference frame isn't the first). Assistant: `set_params` the
   tracks, then `track`, and check `worst_score` and that it didn't
   stop.
3. **First frame or every frame?** With `pattern` first frame, each
   frame is matched against the tape as it was on frame 380; as the
   camera pushes in, the tape grows and goes soft, and the match gets
   worse (here the worst score falls to 0.81). With `pattern` every
   frame, each frame is matched against the one before, so changes in
   size and focus don't matter (worst score 0.998), at the cost of
   tiny errors that can add up over a long shot. For a shot like this,
   where the markers change a lot, every frame is the better choice.
   Check both ways and compare.
4. **Make the tracked CornerPin.** Select PanelTrack and press the
   viewer's **CornerPin** button (assistant: `make_corner_pin`). It makes
   a CornerPin that follows the four tracks: `from` the tracks on the
   reference frame, `to` the tracks on every frame. Name it ScreenTrack.
5. **Check the track** before building on it: make a second CornerPin
   the same way, connect the plate to it and turn on `invert`. It undoes
   the panel's movement: play the shot, and the panel and its tape should
   sit still while the actor moves. Delete it once you're happy.
6. **Build the screen's picture** at its own size: a Constant with a
   custom `format`, and Roto shapes on it (or a Read of a graphic).
7. **Place it on the reference frame.** A CornerPin on the picture
   (ScreenPlace); puke_gui starts its corners at the picture's corners.
   View the Comp (with ScreenPlace selected, its corners still show),
   and drag each corner onto the panel, in order: 1 top left, 2 top
   right, 3 bottom right, 4 bottom left. Keep a margin from the panel's
   edges, keep the edges parallel to the panel's, and cover all the
   tape. Corners can go outside the frame.
8. **Move it with the panel**: connect ScreenPlace to ScreenTrack's
   input.
9. **Match the focus.** Blur after ScreenTrack (in the plate's pixels,
   not the picture's). Compare the screen's edges with the tape's edges,
   on the first frame and the last; if the focus changes, key the blur's
   `size` on both. Here the tape's edges go from black to white over
   about 10 pixels on frame 380 and 16 on frame 427 (a Blur's edges
   spread over about half its `size`).
10. **Merge it over the plate**, and play the whole shot.

## Common mistakes

- **Placing the screen on another frame** than the tracker's reference
  frame. ScreenTrack changes nothing on the reference frame only, so
  that's the frame where ScreenPlace's corners must line up with the
  panel. Place it anywhere else and it's wrong on every frame.
- **One CornerPin doing both jobs**: pinning the picture straight to
  the tracks would stretch it between the tape, not the screen's
  corners. Place it with one CornerPin, move it with another.
- **Tracking with `pattern` first frame** while the markers grow or go
  soft: the track wobbles and the screen swims. Watch the score; switch
  to every frame.
- **Three markers in a line** (or nearly): four points in a line don't
  fix a perspective, and CornerPin says so. Pick markers spread over
  the surface.
- **Blurring before the CornerPin**: the blur is then in the picture's
  pixels, and stretched and squeezed by the warp. Blur after it.
- **A sharp screen on a soft prop**: the first thing anyone notices.
  Match the blur, and key it if the focus changes.
- **Tape peeking out** at the edges: make the screen cover all of it,
  with a margin for the blur, or paint the tape out first.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them. Between
frames 380 and 427 the panel moves left by 40 to 170 pixels and down
by 25 to 75 (its left side more, as it grows).

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Comp | 380 | 1295 598 1325 608 | G | mean | ≤ 0.05 | The screen's dark background is where the panel's green was (0.20 in the plate) |
| Comp | 427 | 1175 641 1205 651 | G | mean | ≤ 0.05 | ... and on the last frame it has moved with the panel (0.17 in the plate) |
| Comp | 427 | 1513 708 1533 728 | R | mean | ≥ 0.8 | The tallest bar is where it should be on the panel |
| Comp | 427 | 855 707 905 757 | R | max | ≤ 0.15 | Marker 1's tape (up to 0.49 in the plate) is covered |
| Comp | 427 | 1598 756 1648 806 | R | max | ≤ 0.15 | Marker 3's tape (up to 0.51) is covered |
| Comp | 404 | 100 100 300 300 | G | mean | 0.2930 to 0.2936 | Away from the screen, the comp is the plate |

By eye: play the shot. The screen shouldn't slide, swim or wobble
against the panel's edges, and its edges should be as soft as the
tape's.

## Going further

- **A screen that glows**: a real screen lights up the room a little.
  Add a soft glow (see the "Glow" recipe) or a faint reflection of the
  actor over it.
- **Grain**: the picture is clean and the plate isn't. On this soft,
  bright plate it barely shows; on a darker one, add AddGrain before the
  merge (see "Matching the plate's grain").
- **Motion blur**: this panel moves up to 6 pixels a frame and is
  soft, so it needs none; for a fast move, add TimeBlur after
  ScreenTrack (see "Motion blur on an animated element").
- **Something in front of the screen** (a hand, a finger touching it):
  key or roto it from the plate, and merge it back over the comp. If it
  covers much of the surface, the track goes wrong there too: connect
  the same roto (drawn a little wide) to a PlanarTracker's matte input,
  and it follows the surface by what can still be seen (where that's
  only a strip, it keeps the surface's shape until it's seen again).
- **No markers, or markers that won't track**: a PlanarTracker follows
  the whole surface (every pixel inside four corners you place on it)
  instead of four points, and makes the same CornerPin. On this shot it
  lines the panel up a little better than the tape tracks do.
- **Markers hidden for part of the shot**: track the frames you can,
  and key the lost track by hand where it's covered, or move it to
  another feature on the same surface.
