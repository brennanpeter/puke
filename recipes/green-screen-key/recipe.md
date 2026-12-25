---
title: Green screen key and despill
summary: Take an actor off a green screen and put them over a new background, keeping the fine detail in their hair and losing the green spill on them.
nodes: Keyer, Roto, Merge, Despill, Shuffle, Premult, Constant
footage: 08_4a 200-223
---

# Green screen key and despill

## What it is

The actor was filmed in front of an evenly lit green screen, so that
everything green can be swapped for a new background. Two jobs:

- **The matte** (alpha): 1 where the actor is, 0 where the screen is,
  and in between at soft edges: hair, motion blur, out-of-focus edges.
- **The color**: green light bounces off the screen onto the actor
  (spill), most of all on hair, shoulders and anything shiny. Left in,
  it outlines the actor in green over the new background.

The two are separate on purpose: the matte comes from the original
plate, the color from a despilled copy of it.

## The graph

```
Plate ─┬─► Key ───────────► Matte (A)
       │   GarbageMatte ──► Matte (B)
       │                      │
       └─► Despill ──► CopyAlpha ◄─┘ (input 2: the matte)
                          │
                       Premult
                          │
          Background ──► Comp (B)    Premult ──► Comp (A)
```

- **Plate** (Read): the green screen footage.
- **Key** (Keyer): pulls the matte by color difference: how much
  greener a pixel is than its red and blue, compared to the screen
  itself. `output` is `matte`, so the matte is in every channel.
- **GarbageMatte** (Roto): a loose shape around the actor and what
  they touch. Everything outside is thrown away, so the Keyer only has
  to be good near the actor: lights, stands, tracking markers and the
  screen's edges don't matter.
- **Matte** (Merge, `in`): the key, inside the garbage matte.
- **Despill** (Despill): limits green to the average of red and blue,
  which takes the green cast off the actor without touching colors that
  have no spill.
- **CopyAlpha** (Shuffle, alpha from `2:A`): the despilled color with
  the matte as its alpha.
- **Premult** (Premult): multiplies the color by the alpha, which is
  what Merge expects. Without it, the screen's despilled gray shows
  through the soft edges.
- **Background** (Constant): a stand-in for the new background: a flat
  mid gray shows both dark and bright fringes. Use your background plate.
- **Comp** (Merge, `over`): the actor (A) over the background (B).

## Step by step

1. **Read the plate.** Look at it on a few frames: where the actor
   goes, how even the screen is, what's in front of it.
2. **Pick the screen color** from a clean patch of screen next to the
   actor, not the brightest or darkest part of the screen. In the GUI:
   the Keyer's `screen_color` Pick button, then drag a box in the
   viewer. Assistant: `pixel_stats` on that patch and use the mean R, G,
   B. Here, about `[0.113, 0.255, 0.065]`.
3. **Look at the matte**, not the comp: the viewer's A channel (`view`
   with `channel: "a"`). Then:
   - Gray where the screen should be black: raise `clip_black` until a
     clean patch of screen measures 0 (`pixel_stats`, A max), and no
     further: every step eats into the hair.
   - Holes in the actor: lower `clip_white`, or raise `gain` a little.
     Check the darkest and most saturated parts of the costume.
   - Noisy edges: `softness` 1 or 2 pixels.
4. **Draw the garbage matte** around the actor and everything that
   should stay, with room to spare (they move), and feather it. Step
   through the clip to check it still covers them. Merge it with the key
   using `in` (garbage matte to B, key to A).
5. **Despill** the plate (not the keyed result): `limit` `average`
   to start. If skin or yellows go gray or magenta, try `max`, which
   removes less.
6. **Combine**: Shuffle the despilled plate (input 1) with the matte
   (input 2), alpha from `2:A`, then Premult, then Merge over the
   background.
7. **Check the edges** over the real background, up close, at 100%:
   hair, hands, and anything moving fast.

## Common mistakes

- **Despilling before keying.** The Keyer needs the green that Despill
  takes out. Key the original plate; despill a separate branch.
- **Crushing the matte** with `clip_black` and `clip_white` until it
  looks clean at a glance. The hair goes hard and the edges chatter.
  Fix the screen with the garbage matte, not the Keyer.
- **Forgetting to premultiply**: a gray or green line around the actor.
- **A tight garbage matte**: the actor walks out of it a few frames
  later. Make it loose; the Keyer handles the edge.
- **Picking the screen color in a hot spot**: the rest of the screen
  keys gray.
- **Keying props that are meant to be replaced.** Here the green box is
  a stand-in for a CG prop: it keys out where it's green, but its
  shadowed face, the sticks and the balls stay. That's fine: the CG
  covers it, or a roto takes it out. Don't wreck the actor's key trying
  to take it out with the Keyer.

## Checking it

Numbers to measure with `pixel_stats` (regions are `x0 y0 x1 y1` in
pixels). puke's tests check the example comp against them.

| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Key | 200 | 100 100 300 200 | A | max | ≤ 0.01 | A clean patch of screen keys to nothing |
| Matte | 200 | 760 500 860 600 | A | min | ≥ 0.99 | The jacket is solid: no holes |
| Matte | 223 | 720 800 840 950 | A | min | ≥ 0.98 | The coat is still inside the garbage matte at the end of the clip |
| Matte | 200 | 800 190 900 210 | A | mean | ≥ 0.7 | The hair is kept, not eaten by the key |
| Despill | 200 | 100 100 300 200 | G | mean | ≤ 0.09 | Green is down to the average of red and blue |
| Comp | 200 | 100 100 300 200 | G | mean | 0.129 to 0.131 | Where the screen was, the background shows untouched |

By eye: zoom in on the hair over the background. Fine strands should
fade out, without a green or dark outline.

## Going further

- **Light wrap**: blur the background, keep it only just inside the
  actor's edge, and add it on top, so the background's light bleeds
  onto the actor.
- **Match the color**: a Grade on the despilled plate, so the actor's
  blacks and overall tint sit in the background's light.
- **Grain**: a soft edge mixes plate grain with a clean background; the
  background needs matching grain (see "Matching the plate's grain" and
  "Denoise and regrain").
- **Core and edge mattes**: for a difficult screen, key twice: a hard
  key for the solid middle, a gentle one for the edges, combined with
  Merge `max`.
