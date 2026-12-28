"""Renders the Blender files puke's tests read, into this folder.

    blender -b --factory-startup -P tests/blender/make_fixtures.py

A white square, 2 units across, moving diagonally in front of an
orthographic camera (10 pixels to a unit, 160 x 100 pixels, transparent
background), rendered with Cycles on frame 2:

  square.exr        moving 10 pixels right and 5 up a frame, with its
                    Vector pass (no motion blur)
  square_fast.exr   moving 40 right and 20 up a frame, with its Vector pass
  square_fast_blur.exr  the same, with Blender's own motion blur (a 0.5
                    frame shutter, centred), for VectorBlur to match
"""

import os

import bpy

HERE = os.path.dirname(os.path.abspath(__file__))


def render(path, per_frame, blur):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    sc.render.engine = "CYCLES"
    sc.cycles.samples = 64
    sc.cycles.use_denoising = False
    sc.render.resolution_x, sc.render.resolution_y, sc.render.resolution_percentage = 160, 100, 100
    sc.render.film_transparent = True
    sc.render.use_motion_blur = blur
    sc.render.motion_blur_shutter = 0.5
    bpy.ops.mesh.primitive_plane_add(size=2)
    square = bpy.context.object
    mat = bpy.data.materials.new("White")
    if bpy.app.version < (5, 0, 0):
        mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    emit = nt.nodes.new("ShaderNodeEmission")
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    nt.links.new(emit.outputs[0], out.inputs[0])
    square.data.materials.append(mat)
    dx, dy = per_frame[0] / 10, per_frame[1] / 10  # units a frame
    for frame in (1, 3):
        square.location = (dx * (frame - 2), dy * (frame - 2), 0)
        square.keyframe_insert("location", frame=frame)
    action = square.animation_data.action
    for fc in getattr(action, "fcurves", []):
        for k in fc.keyframe_points:
            k.interpolation = "LINEAR"
    bpy.ops.object.camera_add(location=(0, 0, 10))
    cam = bpy.context.object
    cam.data.type = "ORTHO"
    cam.data.ortho_scale = 16
    sc.camera = cam
    sc.view_layers[0].use_pass_vector = True
    settings = sc.render.image_settings
    if hasattr(settings, "media_type"):
        settings.media_type = "MULTI_LAYER_IMAGE"
    settings.file_format = "OPEN_EXR_MULTILAYER"
    settings.color_depth = "32"
    sc.frame_set(2)
    sc.render.filepath = os.path.join(HERE, path)
    bpy.ops.render.render(write_still=True)


render("square.exr", (10, 5), False)
render("square_fast.exr", (40, 20), False)
render("square_fast_blur.exr", (40, 20), True)
