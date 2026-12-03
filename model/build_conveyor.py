"""Build the 3D model of conveyor C1 for the web plant view, in Blender 5.3.

    blender -b --factory-startup --python-exit-code 1 -P model/build_conveyor.py -- \
        --glb tools/target/hmi/conveyor.glb [--blend model/conveyor.blend]

Everything is made here from primitives, at real size (1 unit = 1 m), so the
model is ours and rebuilds from this file. It matches the plant simulator
(src/common/conveyor_sim.c): a 3 m belt whose top runs at 0.75 m, photo-eyes
PE1 at 0.3 m and PE2 at 2.9 m, totes 0.4 m long. x runs along the belt from
the tail pulley (x = 0) to the head pulley (x = 3); +y is the operator side.

Objects the web page moves or recolours, by name:
  C1_Belt, C2_Belt          belt loops; u of their UVs is metres along the belt
  C1_PulleyTail/Head, C2_PulleyTail/Head   rotate about their own y axis
  Y3_Gate                   infeed stop blade; raised = blocking
  PE1_Sensor, PE2_Sensor    photo-eye heads (beam drawn by the page)
  PE1_Reflector, PE2_Reflector
  Lamp_Green, Lamp_Red      stack light segments
  M1_Fan                    motor fan cover, turns while M1 runs
  Tote                      one crate, origin at its leading bottom edge; the
                            page clones it for every tote on the belt or infeed
"""
import math
import sys

import bmesh
import bpy
from mathutils import Matrix, Vector

BELT_LEN = 3.0
BELT_TOP = 0.75
BELT_W = 0.45
PULLEY_R = 0.045
BELT_T = 0.006
FRAME_Y = 0.255          # centre of the side frames
PE_X = (0.3, 2.9)
TOTE = (0.40, 0.30, 0.20)
C2_X0, C2_LEN = 3.16, 1.3

MATS = {}


def mat(name, rgb, metal=0.0, rough=0.5, emit=None):
    if name in MATS:
        return MATS[name]
    m = bpy.data.materials.new(name)
    bsdf = next(n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    bsdf.inputs["Base Color"].default_value = (*rgb, 1.0)
    bsdf.inputs["Metallic"].default_value = metal
    bsdf.inputs["Roughness"].default_value = rough
    if emit:
        bsdf.inputs["Emission Color"].default_value = (*emit, 1.0)
        bsdf.inputs["Emission Strength"].default_value = 0.0
    m.diffuse_color = (*rgb, 1.0)
    MATS[name] = m
    return m


def srgb(h):
    """'#rrggbb' to linear RGB."""
    c = [int(h[i:i + 2], 16) / 255 for i in (1, 3, 5)]
    return tuple(v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in c)


def link(ob, coll):
    coll.objects.link(ob)
    return ob


def finish(name, bm, coll, material, loc=(0, 0, 0), bevel=0.0, smooth=False):
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    me.materials.append(material)
    ob = link(bpy.data.objects.new(name, me), coll)
    ob.location = loc
    if smooth:
        me.shade_smooth()
    if bevel > 0:
        b = ob.modifiers.new("Bevel", "BEVEL")
        b.width = bevel
        b.segments = 2
        b.limit_method = "ANGLE"
        b.angle_limit = math.radians(30)
        b.use_clamp_overlap = True
        b.harden_normals = True
        me.shade_smooth()
        w = ob.modifiers.new("WeightedNormal", "WEIGHTED_NORMAL")
        w.keep_sharp = True
    return ob


def box(name, size, loc, material, coll, bevel=0.002):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bmesh.ops.scale(bm, vec=Vector(size), verts=bm.verts)
    return finish(name, bm, coll, material, loc, bevel=min(bevel, min(size) * 0.3))


def cyl(name, r, length, axis, loc, material, coll, segs=24, bevel=0.0, r2=None):
    """Cylinder (or cone, r2) centred on loc, along axis 'x', 'y' or 'z'."""
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=segs, radius1=r, radius2=r if r2 is None else r2, depth=length)
    rot = {"x": Matrix.Rotation(math.pi / 2, 4, "Y"), "y": Matrix.Rotation(math.pi / 2, 4, "X"), "z": Matrix()}[axis]
    bmesh.ops.transform(bm, matrix=rot, verts=bm.verts)
    ob = finish(name, bm, coll, material, loc, bevel=bevel)
    # Smooth the round side, keep the caps flat.
    me = ob.data
    for p in me.polygons:
        p.use_smooth = len(p.vertices) == 4
    return ob


def belt_loop(name, x0, length, coll, material, top=BELT_TOP, width=BELT_W, r=PULLEY_R + BELT_T, segs=16):
    """A closed belt around two pulleys: a stadium path in XZ swept across y.
    u = metres along the belt, so a texture scrolls by the distance travelled."""
    cz = top - r
    path = []
    for i in range(segs + 1):          # head end, from the top going down
        a = math.pi / 2 - math.pi * i / segs
        path.append((x0 + length + r * math.cos(a), cz + r * math.sin(a)))
    for i in range(segs + 1):          # tail end, from the bottom going up
        a = -math.pi / 2 - math.pi * i / segs
        path.append((x0 + r * math.cos(a), cz + r * math.sin(a)))
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new("UVMap")
    hw = width / 2
    ring = [(bm.verts.new((x, -hw, z)), bm.verts.new((x, hw, z))) for x, z in path]
    s = [0.0]
    for i in range(1, len(path) + 1):
        a, b = path[i - 1], path[i % len(path)]
        s.append(s[-1] + math.dist(a, b))
    n = len(path)
    for i in range(n):
        j = (i + 1) % n
        # Path runs clockwise seen from -y (top first, towards +x); this
        # winding gives outward normals.
        f = bm.faces.new((ring[i][0], ring[j][0], ring[j][1], ring[i][1]))
        for loop, (u, v) in zip(f.loops, ((s[i], 0), (s[i + 1], 0), (s[i + 1], 1), (s[i], 1))):
            loop[uv].uv = (u, v)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    ob = finish(name, bm, coll, material, smooth=True)
    return ob


def conveyor_frame(prefix, x0, length, coll, legs):
    alu, slot, steel, foot = MATS["alu"], MATS["slot"], MATS["steel_dark"], MATS["rubber"]
    zc = BELT_TOP - 0.07
    for side, y in (("L", -FRAME_Y), ("R", FRAME_Y)):
        box(f"{prefix}_Side{side}", (length + 0.12, 0.04, 0.12), (x0 + length / 2, y, zc), alu, coll)
        # slot of the aluminium profile, on the outer face
        sy = y + (0.0205 if y > 0 else -0.0205)
        box(f"{prefix}_Slot{side}", (length + 0.10, 0.002, 0.012), (x0 + length / 2, sy, zc), slot, coll, bevel=0)
    for k, lx in enumerate(legs):
        for side, y in (("L", -FRAME_Y), ("R", FRAME_Y)):
            box(f"{prefix}_Leg{k}{side}", (0.04, 0.04, zc - 0.06 - 0.012), (lx, y, (zc - 0.06 + 0.012) / 2), alu, coll)
            box(f"{prefix}_Foot{k}{side}", (0.07, 0.07, 0.012), (lx, y, 0.006), foot, coll)
        box(f"{prefix}_Brace{k}", (0.03, 2 * FRAME_Y - 0.04, 0.03), (lx, 0, 0.18), alu, coll)
    # slider bed under the top belt, between the pulleys
    box(f"{prefix}_Bed", (length - 0.12, BELT_W - 0.01, 0.008), (x0 + length / 2, 0, BELT_TOP - 0.0015 - 0.004), steel, coll, bevel=0)
    for end, px in (("Tail", x0), ("Head", x0 + length)):
        # the belt is drawn as its outer surface: the pulley reaches just inside it
        p = cyl(f"{prefix}_Pulley{end}", PULLEY_R + BELT_T - 0.0015, BELT_W + 0.02, "y", (px, 0, BELT_TOP - BELT_T - PULLEY_R),
                MATS["steel"], coll, segs=32)
        # a visible key on the shaft, so the turning shows
        cyl(f"{prefix}_Shaft{end}", 0.012, 2 * FRAME_Y + 0.06, "y", (0, 0, 0), MATS["steel"], coll, segs=12).parent = p
        box(f"{prefix}_Key{end}", (0.008, 0.02, 0.024), (0, FRAME_Y + 0.035, 0.008), MATS["slot"], coll, bevel=0).parent = p


def build():
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o)
    scene = bpy.context.scene
    scene.unit_settings.system = "METRIC"
    coll = scene.collection

    mat("alu", srgb("#c4c8cc"), metal=1.0, rough=0.35)
    mat("slot", srgb("#2b2e31"), rough=0.6)
    mat("steel", srgb("#9aa0a6"), metal=1.0, rough=0.28)
    mat("steel_dark", srgb("#4b5056"), metal=0.6, rough=0.5)
    mat("rubber", srgb("#1d1f21"), rough=0.85)
    mat("belt", srgb("#26292c"), rough=0.75)
    mat("motor", srgb("#7d8a96"), metal=0.2, rough=0.45)
    mat("gearbox", srgb("#59636d"), metal=0.3, rough=0.5)
    mat("sensor", srgb("#3a3f44"), rough=0.4)
    mat("lens", srgb("#101214"), rough=0.1)
    mat("reflector", srgb("#b8402c"), rough=0.25)
    mat("tote", srgb("#5e7387"), rough=0.55)
    mat("panel", srgb("#d6d8da"), rough=0.5)
    mat("gate", srgb("#e0a526"), metal=0.3, rough=0.45)
    mat("btn_green", srgb("#2f8f46"), rough=0.35)
    mat("btn_red", srgb("#c22b23"), rough=0.35)
    mat("collar", srgb("#e8c21b"), rough=0.4)
    mat("lamp_green", srgb("#1f5c33"), rough=0.2, emit=srgb("#3cff7a"))
    mat("lamp_red", srgb("#5c1f1f"), rough=0.2, emit=srgb("#ff3b30"))

    # --- C1: the 3 m belt conveyor ---
    conveyor_frame("C1", 0.0, BELT_LEN, coll, legs=(0.18, 1.5, 2.82))
    belt_loop("C1_Belt", 0.0, BELT_LEN, coll, MATS["belt"])

    # side guides keep the totes centred: rails on brackets
    for side, y in (("L", -0.172), ("R", 0.172)):
        box(f"C1_Guide{side}", (BELT_LEN - 0.1, 0.012, 0.035), (BELT_LEN / 2, y, BELT_TOP + 0.06), MATS["alu"], coll)
        for k, bx_ in enumerate((0.25, 1.05, 1.95, 2.75)):
            yb = (abs(y) + FRAME_Y) / 2 * (1 if y > 0 else -1)
            box(f"C1_GuideBracket{side}{k}", (0.025, FRAME_Y - abs(y), 0.01), (bx_, yb, BELT_TOP + 0.045), MATS["steel_dark"], coll, bevel=0.001)
            box(f"C1_GuidePost{side}{k}", (0.025, 0.01, 0.1), (bx_, (FRAME_Y - 0.005) * (1 if y > 0 else -1), BELT_TOP - 0.01),
                MATS["steel_dark"], coll, bevel=0.001)

    # --- photo-eyes: retro-reflective, sensor on the operator side ---
    for k, px in enumerate(PE_X, 1):
        zb = BELT_TOP + 0.05
        for side, sgn in (("Sensor", 1), ("Reflector", -1)):
            y = sgn * (FRAME_Y + 0.045)
            box(f"PE{k}_{side}Post", (0.025, 0.025, zb - (BELT_TOP - 0.1) + 0.03), (px, y, (zb + BELT_TOP - 0.1) / 2 + 0.015),
                MATS["steel_dark"], coll, bevel=0.001)
            box(f"PE{k}_{side}Bracket", (0.03, 0.045, 0.006), (px, sgn * (FRAME_Y + 0.02), BELT_TOP - 0.1), MATS["steel_dark"], coll, bevel=0)
        s = box(f"PE{k}_Sensor", (0.032, 0.022, 0.05), (px, FRAME_Y + 0.025, zb), MATS["sensor"], coll, bevel=0.003)
        cyl(f"PE{k}_Lens", 0.008, 0.004, "y", (0, -0.012, 0.006), MATS["lens"], coll, segs=16).parent = s
        box(f"PE{k}_Reflector", (0.05, 0.006, 0.05), (px, -(FRAME_Y + 0.031), zb), MATS["reflector"], coll, bevel=0.002)

    # --- M1: shaft-mounted gear motor at the head pulley, operator side ---
    gx, gy, gz = BELT_LEN, FRAME_Y + 0.085, BELT_TOP - BELT_T - PULLEY_R
    box("M1_Gearbox", (0.16, 0.11, 0.2), (gx - 0.03, gy, gz - 0.04), MATS["gearbox"], coll, bevel=0.01)
    box("M1_TorqueArm", (0.03, 0.01, 0.16), (gx - 0.07, FRAME_Y + 0.025, gz - 0.13), MATS["steel_dark"], coll, bevel=0.001)
    cyl("M1_Flange", 0.07, 0.03, "x", (gx - 0.125, gy, gz - 0.1), MATS["gearbox"], coll, segs=32, bevel=0.003)
    cyl("M1_Motor", 0.062, 0.2, "x", (gx - 0.24, gy, gz - 0.1), MATS["motor"], coll, segs=32)
    for i in range(12):                 # cooling fins
        a = 2 * math.pi * i / 12
        box(f"M1_Fin{i}", (0.18, 0.006, 0.01), (gx - 0.24, gy + 0.066 * math.cos(a), gz - 0.1 + 0.066 * math.sin(a)),
            MATS["motor"], coll, bevel=0).rotation_euler = (a + math.pi / 2, 0, 0)
    cyl("M1_FanCover", 0.064, 0.05, "x", (gx - 0.365, gy, gz - 0.1), MATS["gearbox"], coll, segs=32, bevel=0.004)
    fan = cyl("M1_Fan", 0.05, 0.004, "x", (gx - 0.392, gy, gz - 0.1), MATS["slot"], coll, segs=6)
    box("M1_FanBlade", (0.008, 0.09, 0.012), (0, 0, 0), MATS["slot"], coll, bevel=0).parent = fan
    box("M1_TerminalBox", (0.08, 0.07, 0.04), (gx - 0.22, gy, gz - 0.1 + 0.075), MATS["gearbox"], coll, bevel=0.004)
    cyl("M1_Gland", 0.009, 0.02, "y", (gx - 0.2, gy + 0.045, gz - 0.1 + 0.075), MATS["slot"], coll, segs=12)

    # --- infeed: gravity roller table with the release gate Y3 ---
    ix0, ix1 = -1.0, -0.07
    for side, y in (("L", -FRAME_Y), ("R", FRAME_Y)):
        box(f"IN_Side{side}", (ix1 - ix0, 0.03, 0.07), ((ix0 + ix1) / 2, y, BELT_TOP - 0.045), MATS["alu"], coll)
        for k, lx in enumerate((ix0 + 0.08, ix1 - 0.08)):
            box(f"IN_Leg{k}{side}", (0.035, 0.035, BELT_TOP - 0.08 - 0.012), (lx, y, (BELT_TOP - 0.08 + 0.012) / 2), MATS["alu"], coll)
            box(f"IN_Foot{k}{side}", (0.06, 0.06, 0.012), (lx, y, 0.006), MATS["rubber"], coll)
    n = 12
    for k in range(n):
        rx = ix0 + 0.06 + k * (ix1 - ix0 - 0.1) / (n - 1)
        cyl(f"IN_Roller{k}", 0.024, 2 * FRAME_Y - 0.03, "y", (rx, 0, BELT_TOP - 0.024), MATS["steel"], coll, segs=20)
    for k, lx in enumerate((ix0 + 0.08, ix1 - 0.08)):
        box(f"IN_Brace{k}", (0.03, 2 * FRAME_Y - 0.035, 0.03), (lx, 0, 0.2), MATS["alu"], coll)
    # gate: blade lifts 60 mm out of the gap between infeed and belt
    box("Y3_Cylinder", (0.04, 0.04, 0.12), (-0.035, 0, BELT_TOP - 0.16), MATS["steel"], coll, bevel=0.003)
    box("Y3_Mount", (0.03, 2 * FRAME_Y - 0.03, 0.02), (-0.035, 0, BELT_TOP - 0.23), MATS["steel_dark"], coll, bevel=0.001)
    g = box("Y3_Gate", (0.012, 0.36, 0.08), (-0.035, 0, BELT_TOP - 0.05), MATS["gate"], coll, bevel=0.002)

    # --- C2: downstream conveyor ---
    conveyor_frame("C2", C2_X0, C2_LEN, coll, legs=(C2_X0 + 0.18, C2_X0 + C2_LEN - 0.18))
    belt_loop("C2_Belt", C2_X0, C2_LEN, coll, MATS["belt"])

    # --- operator station: pushbuttons and a two-lamp stack light ---
    sx, sy = -0.55, FRAME_Y + 0.45
    box("OP_Base", (0.25, 0.25, 0.012), (sx, sy, 0.006), MATS["steel_dark"], coll, bevel=0.002)
    box("OP_Post", (0.05, 0.05, 1.1), (sx, sy, 0.56), MATS["alu"], coll)
    pb = box("OP_Box", (0.2, 0.09, 0.26), (sx, sy - 0.07, 1.12), MATS["panel"], coll, bevel=0.006)
    face_y = sy - 0.07 - 0.045
    cyl("OP_Start", 0.016, 0.02, "y", (sx, face_y - 0.006, 1.19), MATS["btn_green"], coll, segs=24, bevel=0.002)
    cyl("OP_Stop", 0.016, 0.02, "y", (sx, face_y - 0.006, 1.13), MATS["btn_red"], coll, segs=24, bevel=0.002)
    cyl("OP_EstopCollar", 0.034, 0.008, "y", (sx, face_y - 0.004, 1.05), MATS["collar"], coll, segs=32)
    cyl("OP_Estop", 0.024, 0.03, "y", (sx, face_y - 0.02, 1.05), MATS["btn_red"], coll, segs=32, bevel=0.006)
    cyl("SL_Pole", 0.012, 0.2, "z", (sx, sy, 1.35), MATS["alu"], coll, segs=16)
    cyl("SL_Base", 0.035, 0.03, "z", (sx, sy, 1.465), MATS["slot"], coll, segs=32, bevel=0.003)
    cyl("Lamp_Green", 0.033, 0.07, "z", (sx, sy, 1.515), MATS["lamp_green"], coll, segs=32)
    cyl("SL_Ring", 0.035, 0.008, "z", (sx, sy, 1.554), MATS["slot"], coll, segs=32)
    cyl("Lamp_Red", 0.033, 0.07, "z", (sx, sy, 1.593), MATS["lamp_red"], coll, segs=32)
    cyl("SL_Cap", 0.035, 0.02, "z", (sx, sy, 1.638), MATS["slot"], coll, segs=32, bevel=0.004)

    # --- the tote: an open crate with handle holes, origin at its leading bottom edge ---
    L, W, H = TOTE
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bmesh.ops.scale(bm, vec=Vector((L, W, H)), verts=bm.verts)
    bmesh.ops.translate(bm, vec=Vector((-L / 2, 0, H / 2)), verts=bm.verts)
    tote = finish("Tote", bm, coll, MATS["tote"], loc=(0, 0, BELT_TOP))
    cutters = []
    def cutter(name, size, loc):
        c = box(name, size, loc, MATS["tote"], coll, bevel=0)
        c.modifiers.clear()
        c.display_type = "WIRE"
        c.hide_render = True
        cutters.append(c)
        return c
    cutter("Tote_CutInner", (L - 0.016, W - 0.016, H), (-L / 2, 0, BELT_TOP + 0.012 + H / 2))
    cutter("Tote_CutHandles", (L + 0.04, 0.11, 0.032), (-L / 2, 0, BELT_TOP + H - 0.04))
    for c in cutters:
        m = tote.modifiers.new(c.name, "BOOLEAN")
        m.object = c
        m.solver = "EXACT"
    b = tote.modifiers.new("Bevel", "BEVEL")
    b.width = 0.003
    b.segments = 2
    b.limit_method = "ANGLE"
    b.use_clamp_overlap = True
    b.harden_normals = True
    tote.data.shade_smooth()
    tote.modifiers.new("WeightedNormal", "WEIGHTED_NORMAL").keep_sharp = True
    return cutters


def export(glb, cutters):
    for o in bpy.data.objects:
        o.select_set(o not in cutters)
    bpy.ops.export_scene.gltf(filepath=glb, use_selection=True, export_format="GLB", export_yup=True,
                              export_apply=True, export_texcoords=True, export_normals=True,
                              export_materials="EXPORT", export_animations=False, export_cameras=False,
                              export_lights=False, export_extras=False)


def main():
    args = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    opts = dict(zip(args[::2], args[1::2]))
    cutters = build()
    dg = bpy.context.evaluated_depsgraph_get()
    tris = 0
    for o in bpy.data.objects:
        if o.type == "MESH" and o not in cutters:
            e = o.evaluated_get(dg)
            m = e.to_mesh()
            m.calc_loop_triangles()
            tris += len(m.loop_triangles)
            e.to_mesh_clear()
    print(f"conveyor model: {len(bpy.data.objects) - len(cutters)} objects, {tris} triangles, {len(MATS)} materials")
    if "--blend" in opts:
        bpy.ops.wm.save_as_mainfile(filepath=bpy.path.abspath(opts["--blend"]))
    if "--glb" in opts:
        export(opts["--glb"], cutters)
        print("wrote", opts["--glb"])


main()
