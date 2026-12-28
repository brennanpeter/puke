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

Then De-light Set (optional, best for shiny CG or CG close to the set)
renders the set's light alone on every frame, twice (a quick, denoised
render each time), and gives the set its own colour: the plate divided by
its light. The plate is already lit, so CG reflecting it or lit by light
bouncing off it would otherwise see the set's light twice. On a test scene
with a known answer, it made the CG about 4 times closer to the truth.
Its renders go to //puke/set_light_#####.exr. Do it again after changing
the lights or the set.

It replaces the set objects' materials. The lighting is yours: match the
plate's (an HDRI of the location in the World, lights where the plate's
lights are); the shadow ratio only knows the light you give it.

To use it, either:
  - run it once from Blender's Text Editor (open this file, press Run
    Script): it adds the panel; or
  - install it as an add-on: Edit > Preferences > Add-ons > Install from Disk,
    pick this file, and tick it.

From a script: import this file and call setup(scene, collection, plate,
first, last), then delight() with the same arguments.
"""

import os
import re

import bpy
from bpy.props import IntProperty, PointerProperty, StringProperty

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


def projected(nt, img, first, last):
    """An image texture of `img` projected through the camera. Window
    coordinates are the camera's view for every ray (reflections and bounce
    too), so the plate lands where it was filmed."""
    coords = nt.nodes.new("ShaderNodeTexCoord")
    tex = nt.nodes.new("ShaderNodeTexImage")
    tex.image = img
    tex.extension = "EXTEND"
    show_frames(tex.image_user, first, last)
    nt.links.new(coords.outputs["Window"], tex.inputs["Vector"])
    return tex.outputs["Color"]


def albedo(nt, plate, first, last, light):
    """The set's own colour: the plate, or with its light (a render of the
    set's light, see delight()) the plate divided by it, between 0 and 1."""
    color = projected(nt, plate, first, last)
    if light is None:
        return color
    divide = nt.nodes.new("ShaderNodeVectorMath")
    divide.operation = "DIVIDE"
    floor = nt.nodes.new("ShaderNodeVectorMath")  # no dividing by black
    floor.operation = "MAXIMUM"
    floor.inputs[1].default_value = (1e-3, 1e-3, 1e-3)
    nt.links.new(projected(nt, light, first, last), floor.inputs[0])
    nt.links.new(color, divide.inputs[0])
    nt.links.new(floor.outputs["Vector"], divide.inputs[1])
    clamp = nt.nodes.new("ShaderNodeVectorMath")  # a surface reflects at most all its light
    clamp.operation = "MINIMUM"
    clamp.inputs[1].default_value = (1.0, 1.0, 1.0)
    nt.links.new(divide.outputs["Vector"], clamp.inputs[0])
    return clamp.outputs["Vector"]


def diffuse_material(name, color_of):
    mat = bpy.data.materials.get(name) or bpy.data.materials.new(name)
    use_nodes(mat)
    nt = mat.node_tree
    nt.nodes.clear()
    diffuse = nt.nodes.new("ShaderNodeBsdfDiffuse")
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    nt.links.new(color_of(nt), diffuse.inputs["Color"])
    nt.links.new(diffuse.outputs["BSDF"], out.inputs["Surface"])
    for i, node in enumerate(nt.nodes):
        node.location = (i * 220 - 900, (i % 2) * -200)
    return mat


def set_material(img, first, last, light=None):
    """A diffuse surface of the set's colour (the plate, or de-lit), projected through the camera."""
    return diffuse_material(MATERIAL, lambda nt: albedo(nt, img, first, last, light))


def light_material(img, first, last, light=None):
    """For rendering the set's light: white to the camera, so what it sees
    is the light alone, and the set's colour to everything else, so light
    bouncing off the set is coloured by it."""
    def color_of(nt):
        path = nt.nodes.new("ShaderNodeLightPath")
        mix = nt.nodes.new("ShaderNodeMix")
        mix.data_type = "RGBA"
        # Its inputs and output come in one of each type; the colour ones.
        a, b = (next(i for i in mix.inputs if i.name == n and i.type == "RGBA") for n in ("A", "B"))
        b.default_value = (1, 1, 1, 1)
        nt.links.new(path.outputs["Is Camera Ray"], mix.inputs["Factor"])
        nt.links.new(albedo(nt, img, first, last, light), a)
        return next(o for o in mix.outputs if o.type == "RGBA")
    return diffuse_material(MATERIAL + " Light", color_of)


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


def set_objects(collection):
    if collection is None:
        raise ValueError("choose the collection of the set's geometry")
    objects = [o for o in collection.all_objects if o.type == "MESH"]
    if not objects:
        raise ValueError(f"the collection '{collection.name}' has no meshes")
    return objects


def use_material(objects, mat):
    for obj in objects:
        obj.data.materials.clear()
        obj.data.materials.append(mat)


def setup(scene, collection, plate, first, last, output="//puke/render_#####"):
    """Sets the scene up; returns the number of set objects."""
    objects = set_objects(collection)
    if last < first:
        raise ValueError("the plate's last frame is before its first")
    img = plate_image(plate, first, last)
    use_material(objects, set_material(img, first, last))
    for obj in objects:
        obj.is_shadow_catcher = True
    set_output(scene, output)
    w, h = img.get("puke_size", img.size)
    if w and h:
        scene.render.resolution_x, scene.render.resolution_y = w, h
        scene.render.resolution_percentage = 100
    scene.frame_start, scene.frame_end = first, last
    if scene.camera:
        show_plate_in_camera(scene.camera, img, first, last)
    return len(objects)


GEOMETRY = {"MESH", "CURVE", "SURFACE", "META", "FONT", "VOLUME", "POINTCLOUD", "CURVES", "GPENCIL", "GREASEPENCIL"}


def delight(scene, collection, plate, first, last, samples=64, output="//puke/set_light_#####.exr"):
    """Gives the set its own colour (the plate divided by the set's light)
    in place of the plate, after setup(). The CG's reflections of the set and
    the light bouncing off it onto the CG are then right: with the plate,
    which is already lit, they're lit twice.

    Renders the set's light on every frame (the set alone, the CG hidden, at
    `samples` samples, denoised) to `output`, twice: the second time with the
    set coloured by the first's result, for light bouncing between parts of
    the set. Returns the number of set objects."""
    objects = set_objects(collection)
    img = plate_image(plate, first, last)
    r = scene.render
    settings = r.image_settings
    saved = {
        "filepath": r.filepath,
        "film_transparent": r.film_transparent,
        "frames": (scene.frame_start, scene.frame_end, scene.frame_current),
        "samples": scene.cycles.samples,
        "denoise": scene.cycles.use_denoising,
        "format": [(a, getattr(settings, a)) for a in ("media_type", "file_format", "color_depth", "exr_codec")
                   if hasattr(settings, a)],
        "catchers": [(o, o.is_shadow_catcher) for o in objects],
        "hidden": [(o, o.hide_render) for o in scene.objects],
        "materials": [(o, list(o.data.materials)) for o in objects],
    }
    try:
        for o in scene.objects:  # the set alone: other geometry (the CG) hidden, lights kept
            if o.type in GEOMETRY and o not in objects:
                o.hide_render = True
        for o in objects:
            o.is_shadow_catcher = False
        r.engine = "CYCLES"
        scene.cycles.samples = samples
        scene.cycles.use_denoising = True
        if hasattr(settings, "media_type"):
            settings.media_type = "IMAGE"
        settings.file_format = "OPEN_EXR"
        settings.color_depth = "32"
        settings.exr_codec = "ZIP"
        scene.frame_start, scene.frame_end = first, last
        root, ext = os.path.splitext(output)
        light = None
        for path in (root + "_first" + ext, output):
            use_material(objects, light_material(img, first, last, light))
            r.filepath = path
            bpy.ops.render.render(animation=True)
            light = plate_image(path, first, last)
            light.reload()  # rendered again over an image Blender may have loaded
    finally:
        r.filepath = saved["filepath"]
        r.film_transparent = saved["film_transparent"]
        scene.frame_start, scene.frame_end, frame = saved["frames"]
        scene.frame_set(frame)
        scene.cycles.samples = saved["samples"]
        scene.cycles.use_denoising = saved["denoise"]
        for attr, value in saved["format"]:
            setattr(settings, attr, value)
        for o, value in saved["catchers"]:
            o.is_shadow_catcher = value
        for o, value in saved["hidden"]:
            o.hide_render = value
        for o, mats in saved["materials"]:
            o.data.materials.clear()
            for m in mats:
                o.data.materials.append(m)
    use_material(objects, set_material(img, first, last, light))
    return len(objects)


class RENDER_OT_puke_set_extension(bpy.types.Operator):
    """Make the set collection shadow catchers showing the plate, and set the render up for puke"""

    bl_idname = "render.puke_set_extension"
    bl_label = "Set Up for puke"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        s = context.scene
        try:
            n = setup(s, s.puke_set_collection, s.puke_plate, s.puke_plate_first, s.puke_plate_last)
        except (ValueError, RuntimeError) as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, f"{n} set object(s) ready: render the animation for puke")
        return {"FINISHED"}


class RENDER_OT_puke_delight_set(bpy.types.Operator):
    """Render the set's light (the set alone, every frame) and give the set its own colour, the plate divided by it, so the CG's reflections and bounce of the set are right"""

    bl_idname = "render.puke_delight_set"
    bl_label = "De-light Set"
    bl_options = {"REGISTER", "UNDO"}

    def execute(self, context):
        s = context.scene
        try:
            n = delight(s, s.puke_set_collection, s.puke_plate, s.puke_plate_first, s.puke_plate_last)
        except (ValueError, RuntimeError) as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        self.report({"INFO"}, f"{n} set object(s) de-lit: render the animation for puke")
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
        col.operator(RENDER_OT_puke_set_extension.bl_idname)
        col.operator(RENDER_OT_puke_delight_set.bl_idname)


PROPS = {
    "puke_set_collection": PointerProperty(
        name="Set", type=bpy.types.Collection, description="The rough geometry of the filmed set"
    ),
    "puke_plate": StringProperty(
        name="Plate", subtype="FILE_PATH", description="The plate's files, with #### for the frame number"
    ),
    "puke_plate_first": IntProperty(name="First", default=1001, description="The plate's first frame"),
    "puke_plate_last": IntProperty(name="Last", default=1100, description="The plate's last frame"),
}
CLASSES = (RENDER_OT_puke_set_extension, RENDER_OT_puke_delight_set, RENDER_PT_puke_set_extension)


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
