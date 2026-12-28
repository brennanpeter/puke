"""Sets up a Blender scene to render CG for a puke comp: Render Properties >
puke Set Extension.

You line up rough geometry of the filmed set (the "set": a ground plane, a
table top, walls) with the plate through the shot's camera, add your CG and
lights, and press Set Up for puke. Rendering then writes, for each frame, a
multilayer EXR that puke reads with one Read node:

  - R, G, B, A (Blender's Combined pass): the CG on its own, over
    transparency, hidden where the set is in front of it;
  - Shadow Catcher.R/G/B: how much the CG changes the light on the set, as a
    ratio: 1 where it changes nothing, below 1 in its shadows, above 1 where
    it bounces or glows light onto the set;
  - Vector.X/Y/Z/W: how the CG moves, for VectorBlur in puke (with Blender's
    motion blur off).

In puke: the plate multiplied by the ratio (the CG's shadows and bounce on
the real set, keeping the plate's own pixels and grain), then the CG over it.
The "Set extension with Blender" recipe in puke's recipe book shows how.

What Set Up for puke does:
  - makes every object in the set collection a shadow catcher (Cycles: the
    camera sees through it, and it occludes CG behind it), with a diffuse
    surface of the plate, projected through the camera: CG then picks up the
    set's real colors in its reflections and bounce light;
  - shows the plate behind the camera's view, to line the set up with;
  - sets Cycles, a transparent film, the Shadow Catcher and Vector passes,
    the plate's size and frames, and multilayer EXR output (half float).

It replaces the set objects' materials. The lighting is yours: match the
plate's (an HDRI of the location in the World, lights where the plate's
lights are); the shadow ratio only knows the light you give it.

To use it, either:
  - run it once from Blender's Text Editor (open this file, press Run
    Script): it adds the panel; or
  - install it as an add-on: Edit > Preferences > Add-ons > Install from Disk,
    pick this file, and tick it.

From a script: import this file and call setup(scene, collection, plate,
first, last).
"""

import os
import re

import bpy
from bpy.props import FloatProperty, IntProperty, PointerProperty, StringProperty

bl_info = {
    "name": "puke Set Extension",
    "author": "puke contributors",
    "version": (1, 0),
    "blender": (3, 6, 0),
    "location": "Properties > Render > puke Set Extension",
    "description": "Renders CG, its shadows and its bounce light on the filmed set, for the puke compositor",
    "category": "Render",
}

MATERIAL = "puke Set"


def use_nodes(datablock):
    """Turns on nodes for a material or world (always on from Blender 5.0)."""
    if bpy.app.version < (5, 0, 0):
        datablock.use_nodes = True


def plate_image(path, first, last):
    """The plate as an image sequence (path with #### or a frame number in it)."""
    path = bpy.path.abspath(path)
    hashes = re.search(r"#+", path)
    if hashes:  # plate.####.exr: the first frame's file
        path = path[: hashes.start()] + str(first).zfill(len(hashes.group())) + path[hashes.end() :]
    if not os.path.exists(path):
        raise ValueError(f"no plate file at {path}")
    img = bpy.data.images.load(path, check_existing=True)
    img["puke_size"] = tuple(img.size)  # known while it's one file (a sequence's isn't, headless)
    img.source = "SEQUENCE" if last > first else "FILE"
    return img


def show_frames(user, first, last):
    """Makes an image user show the file numbered like the scene's frame."""
    user.frame_start = first
    user.frame_offset = first - 1
    user.frame_duration = max(1, last - first + 1)
    user.use_auto_refresh = True
    user.use_cyclic = False


def set_material(img, first, last, bounce):
    """A diffuse surface of the plate, projected through the camera."""
    mat = bpy.data.materials.get(MATERIAL) or bpy.data.materials.new(MATERIAL)
    use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    coords = nt.nodes.new("ShaderNodeTexCoord")
    tex = nt.nodes.new("ShaderNodeTexImage")
    tex.image = img
    tex.extension = "EXTEND"
    show_frames(tex.image_user, first, last)
    scale = nt.nodes.new("ShaderNodeVectorMath")
    scale.operation = "SCALE"
    scale.inputs["Scale"].default_value = bounce
    diffuse = nt.nodes.new("ShaderNodeBsdfDiffuse")
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    # Window coordinates are the camera's view, for every ray (reflections
    # and bounce too), so the plate lands where it was filmed.
    nt.links.new(coords.outputs["Window"], tex.inputs["Vector"])
    nt.links.new(tex.outputs["Color"], scale.inputs[0])
    nt.links.new(scale.outputs["Vector"], diffuse.inputs["Color"])
    nt.links.new(diffuse.outputs["BSDF"], out.inputs["Surface"])
    for i, node in enumerate((coords, tex, scale, diffuse, out)):
        node.location = (i * 250 - 500, 0)
    return mat


def set_output(scene, output):
    r = scene.render
    r.engine = "CYCLES"
    r.film_transparent = True
    settings = r.image_settings
    if hasattr(settings, "media_type"):  # Blender 5.0 on: choose multilayer first
        settings.media_type = "MULTI_LAYER_IMAGE"
    settings.file_format = "OPEN_EXR_MULTILAYER"
    settings.color_depth = "16"
    settings.exr_codec = "ZIP"
    r.filepath = output
    for layer in scene.view_layers:
        if hasattr(layer, "cycles") and hasattr(layer.cycles, "use_pass_shadow_catcher"):
            layer.cycles.use_pass_shadow_catcher = True
        else:
            layer.use_pass_shadow_catcher = True
        layer.use_pass_vector = True  # for VectorBlur in puke (Blender leaves it out with motion blur on)


def show_plate_in_camera(camera, img, first, last):
    cam = camera.data
    bg = next((b for b in cam.background_images if b.image == img), None) or cam.background_images.new()
    bg.image = img
    show_frames(bg.image_user, first, last)
    bg.alpha = 1.0
    cam.show_background_images = True


def setup(scene, collection, plate, first, last, bounce=1.0, output="//puke/render_#####"):
    """Sets the scene up; returns the number of set objects."""
    if collection is None:
        raise ValueError("choose the collection of the set's geometry")
    if last < first:
        raise ValueError("the plate's last frame is before its first")
    objects = [o for o in collection.all_objects if o.type == "MESH"]
    if not objects:
        raise ValueError(f"the collection '{collection.name}' has no meshes")
    img = plate_image(plate, first, last)
    mat = set_material(img, first, last, bounce)
    for obj in objects:
        obj.is_shadow_catcher = True
        obj.data.materials.clear()
        obj.data.materials.append(mat)
    set_output(scene, output)
    w, h = img.get("puke_size", img.size)
    if w and h:
        scene.render.resolution_x, scene.render.resolution_y = w, h
        scene.render.resolution_percentage = 100
    scene.frame_start, scene.frame_end = first, last
    if scene.camera:
        show_plate_in_camera(scene.camera, img, first, last)
    return len(objects)


class RENDER_OT_puke_set_extension(bpy.types.Operator):
    """Make the set collection shadow catchers showing the plate, and set the render up for puke"""

    bl_idname = "render.puke_set_extension"
    bl_label = "Set Up for puke"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        s = context.scene
        try:
            n = setup(s, s.puke_set_collection, s.puke_plate, s.puke_plate_first, s.puke_plate_last, s.puke_bounce)
        except (ValueError, RuntimeError) as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, f"{n} set object(s) ready: render the animation for puke")
        return {"FINISHED"}


class RENDER_PT_puke_set_extension(bpy.types.Panel):
    bl_label = "puke Set Extension"
    bl_space_type = "PROPERTIES"
    bl_region_type = "WINDOW"
    bl_context = "render"
    bl_options = {"DEFAULT_CLOSED"}

    def draw(self, context):
        s = context.scene
        col = self.layout.column()
        col.prop(s, "puke_set_collection")
        col.prop(s, "puke_plate")
        row = col.row(align=True)
        row.prop(s, "puke_plate_first")
        row.prop(s, "puke_plate_last")
        col.prop(s, "puke_bounce")
        col.operator(RENDER_OT_puke_set_extension.bl_idname)


PROPS = {
    "puke_set_collection": PointerProperty(
        name="Set", type=bpy.types.Collection, description="The rough geometry of the filmed set"
    ),
    "puke_plate": StringProperty(
        name="Plate", subtype="FILE_PATH", description="The plate's files, with #### for the frame number"
    ),
    "puke_plate_first": IntProperty(name="First", default=1001, description="The plate's first frame"),
    "puke_plate_last": IntProperty(name="Last", default=1100, description="The plate's last frame"),
    "puke_bounce": FloatProperty(
        name="Bounce",
        default=1.0,
        min=0.0,
        soft_max=2.0,
        description="How strongly the set's colors (the plate) light the CG by bounce and reflection",
    ),
}
CLASSES = (RENDER_OT_puke_set_extension, RENDER_PT_puke_set_extension)


def register():
    for name, prop in PROPS.items():
        setattr(bpy.types.Scene, name, prop)
    for cls in CLASSES:
        bpy.utils.register_class(cls)


def unregister():
    for cls in reversed(CLASSES):
        bpy.utils.unregister_class(cls)
    for name in PROPS:
        delattr(bpy.types.Scene, name)


if __name__ == "__main__":
    try:
        unregister()  # run again from the Text Editor: replace the old one
    except (RuntimeError, ValueError, AttributeError):
        pass
    register()
