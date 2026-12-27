"""Exports a Blender camera for puke: File > Export > puke Camera (.json).

puke reads the file with File > Import Camera (or Graph.import_camera in
Python, or the assistant's import_camera tool), making a Camera node keyed on
every frame, for Cards to see through.

To use it, either:
  - run it once from Blender's Text Editor (open this file, press Run Script):
    it adds the menu item and opens the export straight away; or
  - install it as an add-on: Edit > Preferences > Add-ons > Install from Disk,
    pick this file, and tick it.

It exports the scene's camera (or the selected camera) over the scene's frame
range, with everything that moves it (parents, constraints such as a solved
camera's Camera Solver) baked into its position and rotation on each frame.
Rotations are degrees in XYZ order, as Blender shows them; the sensor width
is given across the frame's width, whatever the camera's Sensor Fit.

The file is JSON:
  {"puke_camera": 1, "name": "Camera", "resolution": [1920, 1080],
   "frames": [{"frame": 1, "translate": [x, y, z], "rotate": [x, y, z],
               "focal_length": 35.0, "sensor_width": 36.0}, ...]}
"""

import json
import math

import bpy
from bpy.props import StringProperty
from bpy_extras.io_utils import ExportHelper

bl_info = {
    "name": "puke Camera export",
    "author": "puke contributors",
    "version": (1, 0),
    "blender": (3, 6, 0),
    "location": "File > Export > puke Camera (.json)",
    "description": "Exports a camera, keyed on every frame, for the puke compositor",
    "category": "Import-Export",
}


def sensor_width_across(cam, scene):
    """The sensor's width across the frame's width, in mm."""
    r = scene.render
    width = r.resolution_x * r.pixel_aspect_x
    height = r.resolution_y * r.pixel_aspect_y
    fit = cam.sensor_fit
    if fit == "AUTO":
        # Sensor Width spans the frame's longer side.
        return cam.sensor_width if width >= height else cam.sensor_width * width / height
    if fit == "HORIZONTAL":
        return cam.sensor_width
    return cam.sensor_height * width / height  # VERTICAL


def camera_frames(obj, scene):
    """Each frame's values, and any warnings."""
    cam = obj.data
    warnings = []
    if cam.type != "PERSP":
        raise ValueError(f"{obj.name} is {cam.type.lower()}: only perspective cameras can be exported")
    if cam.shift_x != 0 or cam.shift_y != 0:
        warnings.append("the lens shift isn't exported (puke's camera has none)")
    if scene.render.pixel_aspect_x != scene.render.pixel_aspect_y:
        warnings.append("non-square pixels aren't supported yet")
    frames = []
    previous = None
    current = scene.frame_current
    try:
        for f in range(scene.frame_start, scene.frame_end + 1):
            scene.frame_set(f)
            m = obj.matrix_world
            # The rotation nearest the last frame's, so keys don't jump by 360.
            euler = m.to_3x3().normalized().to_euler("XYZ", previous) if previous else \
                m.to_3x3().normalized().to_euler("XYZ")
            previous = euler
            frames.append({
                "frame": f,
                "translate": [round(v, 7) for v in m.to_translation()],
                "rotate": [round(math.degrees(a), 6) for a in euler],
                "focal_length": round(cam.lens, 6),
                "sensor_width": round(sensor_width_across(cam, scene), 6),
            })
    finally:
        scene.frame_set(current)
    return frames, warnings


def export_camera(path, obj=None, scene=None):
    """Writes `obj` (default: the scene's camera) to `path`. Returns warnings."""
    scene = scene or bpy.context.scene
    obj = obj or scene.camera
    if obj is None or obj.type != "CAMERA":
        raise ValueError("no camera: select one, or set the scene's camera")
    frames, warnings = camera_frames(obj, scene)
    doc = {
        "puke_camera": 1,
        "name": obj.name,
        "resolution": [scene.render.resolution_x, scene.render.resolution_y],
        "frames": frames,
    }
    # One frame to a line: small, and readable.
    head = json.dumps({k: v for k, v in doc.items() if k != "frames"})[:-1]
    lines = ",\n  ".join(json.dumps(f) for f in frames)
    with open(path, "w", encoding="utf-8") as f:
        f.write(head + ',\n "frames": [\n  ' + lines + "\n ]\n}\n")
    return warnings


class EXPORT_OT_puke_camera(bpy.types.Operator, ExportHelper):
    """Export the camera, keyed on every frame, for puke"""

    bl_idname = "export_scene.puke_camera"
    bl_label = "Export puke Camera"
    filename_ext = ".json"
    filter_glob: StringProperty(default="*.json", options={"HIDDEN"})

    def execute(self, context):
        active = context.active_object
        obj = active if active is not None and active.type == "CAMERA" else context.scene.camera
        try:
            warnings = export_camera(self.filepath, obj, context.scene)
        except ValueError as e:
            self.report({"ERROR"}, str(e))
            return {"CANCELLED"}
        for w in warnings:
            self.report({"WARNING"}, w)
        self.report({"INFO"}, f"Exported {obj.name} to {self.filepath}")
        return {"FINISHED"}


def menu_item(self, context):
    self.layout.operator(EXPORT_OT_puke_camera.bl_idname, text="puke Camera (.json)")


def register():
    bpy.utils.register_class(EXPORT_OT_puke_camera)
    bpy.types.TOPBAR_MT_file_export.append(menu_item)


def unregister():
    bpy.types.TOPBAR_MT_file_export.remove(menu_item)
    bpy.utils.unregister_class(EXPORT_OT_puke_camera)


if __name__ == "__main__":
    try:
        unregister()  # run again from the Text Editor: replace the old one
    except (RuntimeError, ValueError):
        pass
    register()
    bpy.ops.export_scene.puke_camera("INVOKE_DEFAULT")
