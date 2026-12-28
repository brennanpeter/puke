"""Builds the Blender scene for the "Set extension with Blender" recipe and
renders its CG for puke: cg.exr, next to this file.

Run it from the repository's top folder, with the recipe's footage
downloaded (python3 recipes/get_footage.py set-extension):

    blender -b -P recipes/set-extension/blender_scene.py
    blender -b -P recipes/set-extension/blender_scene.py -- --save desk.blend   # also keep the scene

The shot (Tears of Steel 04_4a) is locked off, so one frame of CG serves the
whole shot. The scene is what you'd build by hand: a camera lined up with the
plate, rough geometry of the set (the desk top and the book on it), CG
standing on the book, and lights matching the plate's. Then
tools/blender/puke_set_extension.py sets it up for puke and de-lights the set.
"""

import math
import os
import sys
import tempfile

import bpy

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def load_addon():
    """tools/blender/puke_set_extension.py, under a name of its own, so it
    doesn't clash with the add-on if that's installed too."""
    import importlib.util

    path = os.path.join(ROOT, "tools", "blender", "puke_set_extension.py")
    spec = importlib.util.spec_from_file_location("puke_set_extension_for_recipe", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


puke_set_extension = load_addon()

PLATE = os.path.join(ROOT, "recipes", "footage", "04_4a", "04_4a_#####.exr")
FIRST, LAST = 200, 223


def args():
    rest = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    return {"save": rest[rest.index("--save") + 1] if "--save" in rest else None}


def in_collection(obj, collection):
    for c in obj.users_collection:
        c.objects.unlink(obj)
    collection.objects.link(obj)
    return obj


def material(name, color, roughness, metallic=0.0):
    mat = bpy.data.materials.new(name)
    puke_set_extension.use_nodes(mat)
    bsdf = mat.node_tree.nodes["Principled BSDF"]
    bsdf.inputs["Base Color"].default_value = (*color, 1)
    bsdf.inputs["Roughness"].default_value = roughness
    bsdf.inputs["Metallic"].default_value = metallic
    return mat


def build(scene):
    # The camera: level, 22 cm above the desk top and 1.11 m back from its
    # front edge, 35 mm on a 36 mm sensor, lined up by eye with a grid on the
    # desk (its front edge lands on the plate's, at y 874).
    bpy.ops.object.camera_add(location=(0, -1.11, 0.22), rotation=(math.radians(90), 0, 0))
    cam = bpy.context.object
    cam.name = "Camera"
    cam.data.lens = 35
    cam.data.sensor_width = 36
    scene.camera = cam

    # The set: the desk top (z = 0, front edge at y = 0) and the open book on
    # it, 2 cm thick. Rough is fine: it only has to catch shadows where the
    # CG casts them.
    set_col = bpy.data.collections.new("Set")
    scene.collection.children.link(set_col)
    bpy.ops.mesh.primitive_plane_add(size=1, location=(0, 0.6, 0))
    desk = in_collection(bpy.context.object, set_col)
    desk.name = "Desk"
    desk.scale = (2.4, 1.2, 1)
    bpy.ops.mesh.primitive_cube_add(size=1, location=(0.018, 0.1, 0.01))
    book = in_collection(bpy.context.object, set_col)
    book.name = "Book"
    book.scale = (0.2, 0.2, 0.02)

    # The CG, standing on the book: Suzanne and a chrome ball.
    cg_col = bpy.data.collections.new("CG")
    scene.collection.children.link(cg_col)
    bpy.ops.mesh.primitive_monkey_add(size=1)
    monkey = in_collection(bpy.context.object, cg_col)
    monkey.name = "Suzanne"
    monkey.scale = (0.035, 0.035, 0.035)
    monkey.rotation_euler = (math.radians(-10), 0, math.radians(-15))
    modifier = monkey.modifiers.new("Smooth", "SUBSURF")
    modifier.levels = modifier.render_levels = 2
    bpy.ops.object.shade_smooth()
    bpy.context.view_layer.update()
    lowest = min((monkey.matrix_world @ v.co).z for v in monkey.data.vertices)
    monkey.location = (-0.01, 0.1, 0.02 - lowest)
    monkey.data.materials.append(material("Glaze", (0.75, 0.1, 0.08), 0.25))

    bpy.ops.mesh.primitive_uv_sphere_add(radius=0.016, location=(0.075, 0.05, 0.02 + 0.016), segments=64, ring_count=32)
    ball = in_collection(bpy.context.object, cg_col)
    ball.name = "Ball"
    bpy.ops.object.shade_smooth()
    ball.data.materials.append(material("Chrome", (0.9, 0.9, 0.9), 0.05, metallic=1.0))

    # The light, as on the plate's mugs and cups: lit from the left and the
    # front left, by the desk lamp (to the left, behind) and a big soft warm
    # key, with a dim warm room around.
    bpy.ops.object.light_add(type="POINT", location=(-0.31, 0.8, 0.18))
    lamp = bpy.context.object
    lamp.name = "Desk lamp"
    lamp.data.energy = 3
    lamp.data.shadow_soft_size = 0.05
    lamp.data.color = (1.0, 0.7, 0.4)
    bpy.ops.object.light_add(type="AREA", location=(-1.0, -0.6, 0.45))
    key = bpy.context.object
    key.name = "Key"
    key.data.energy = 45
    key.data.size = 0.8
    key.data.color = (1.0, 0.78, 0.55)
    key.rotation_euler = (math.radians(68), 0, math.radians(-60))
    world = bpy.data.worlds.new("Room")
    puke_set_extension.use_nodes(world)
    world.node_tree.nodes["Background"].inputs["Color"].default_value = (0.09, 0.06, 0.04, 1)
    scene.world = world

    scene.cycles.samples = 256
    scene.cycles.use_denoising = True
    return set_col


def main():
    a = args()
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    set_col = build(scene)
    puke_set_extension.setup(scene, set_col, PLATE, FIRST, LAST)
    # De-light the set, from one frame: the camera, set and CG don't move.
    # Its render of the set's light goes next to the saved scene, or (when
    # it isn't kept) somewhere temporary.
    folder = os.path.join(os.path.dirname(os.path.abspath(a["save"])), "puke") if a["save"] else tempfile.mkdtemp()
    puke_set_extension.delight(scene, set_col, PLATE, FIRST, FIRST, output=os.path.join(folder, "set_light_#####.exr"))
    if a["save"]:
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(a["save"]))
    scene.frame_set(FIRST)
    scene.render.filepath = os.path.join(HERE, "cg.exr")
    bpy.ops.render.render(write_still=True)


main()
