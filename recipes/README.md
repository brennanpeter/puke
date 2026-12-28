# puke's recipe book

How to make effects in puke, one recipe each: what the effect is, the
node graph and why each node is there, step by step, common mistakes,
and numbers to check your result against. Each comes with a working
example comp to open in puke_gui and take apart.

AI assistants read the same recipes through puke's MCP server
(`list_recipes`, `read_recipe`), so you and your assistant work from
the same method, and it can measure your comp against the recipe's
checks.

| Recipe | What it does |
| --- | --- |
| [Green screen key and despill](green-screen-key/recipe.md) | An actor off a green screen and over a new background, keeping hair detail and losing the spill |
| [Glow](glow/recipe.md) | Bright lights blooming into the air around them |
| [Sign replacement with a tracked patch](sign-replacement/recipe.md) | A new sign stuck to a wall in a moving shot, with the plate's light, focus and motion blur |
| [Motion blur on an animated element](motion-blur/recipe.md) | An element animated in the comp, smeared along its path like everything the camera filmed |
| [Retime and speed ramp](retime/recipe.md) | Slow motion, fast motion and ramps between them, holding, blending or following the motion between frames |
| [Matching the plate's grain](grain-matching/recipe.md) | Clean elements grained like the footage, measured from the plate |
| [Denoise and regrain](denoise-regrain/recipe.md) | Comp on a denoised plate, then put the plate's own grain back |
| [Screen replacement in perspective](screen-replacement/recipe.md) | A picture pinned to a screen seen at an angle, tracked by four markers, with the plate's focus |
| [Paint that follows skin](paint-that-follows/recipe.md) | A scar painted on one frame that bends and moves with a turning face, and takes the shot's light |
| [Set extension with Blender](set-extension/recipe.md) | CG rendered in Blender standing in the filmed set, casting shadows on it and lit by its colors |

## The footage

The examples use shots from [Tears of Steel](https://mango.blender.org),
(CC) Blender Foundation | mango.blender.org, under the Creative Commons
Attribution 3.0 license. They aren't in the repository (about 7 MB a
frame, about 1.2 GB for all the recipes so far); download the frames
the recipes use, into `recipes/footage/`:

```sh
python3 recipes/get_footage.py                     # all of them
python3 recipes/get_footage.py green-screen-key    # one recipe's
```

Then open a recipe's `example.puke` in puke_gui.

Where puke is installed (with CMake or pip), the command is
`puke-get-footage` (or `get_footage.py` in the installed recipe book),
and the footage goes into `~/.local/share/puke/recipes` (or
`$PUKE_RECIPES_HOME`), with copies of the recipes' folders next to it:
open the example comps from there.

## Writing a recipe

A recipe is a folder here named for the effect (`green-screen-key`),
holding `recipe.md` and `example.puke`. `ctest` (the `recipes` test)
checks every recipe, so follow the format:

- **Front matter** at the top, between `---` lines: `title`, `summary`
  (one sentence), `nodes` (the node types it uses, comma separated) and
  `footage` (a Tears of Steel shot and frame range, `08_4a 200-223`).
- **Sections** (`##`, in this order): What it is, The graph, Step by
  step, Common mistakes, Checking it. Going further is optional.
- **Checking it** has a table with the columns Node, Frame, Region
  (`x0 y0 x1 y1`), Channel, Stat (`min`, `max` or `mean`, as
  `pixel_stats` gives them, or `noise` or `grain_size`, as
  `measure_grain` does), Expect (`≤ 0.01`, `≥ 0.9` or `0.1 to 0.2`) and
  Why. The test renders each
  node in the example comp over the region and checks the stat, so a
  recipe can't quietly break when a node changes. Pick regions an
  artist can find too: a clean patch of screen, the middle of a jacket.
- **The example comp** reads its footage by a relative path,
  `../footage/<shot>/<shot>_#####.exr`, uses the shot's own frame
  numbers, and uses every node type in `nodes`. It may also read a small
  file kept in the recipe's folder (a CG render), with the script that
  makes it.

Write for an artist who knows the basics of compositing but not this
effect, and for an assistant that will follow it on a different shot:
say why, not only what, and how to tell it worked.
