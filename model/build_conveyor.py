"""Build the 3D model of conveyor C1 for the web plant view, in Blender 5.3.

    blender -b --factory-startup --python-exit-code 1 -P model/build_conveyor.py -- \
        --glb tools/target/hmi/conveyor.glb [--blend model/conveyor.blend]

Everything is made here from primitives, at real size (1 unit = 1 m), so the
model is ours and rebuilds from this file. It matches the plant simulator
(src/common/conveyor_sim.c): a 3 m belt whose top runs at 0.75 m, photo-eyes
PE1 at 0.3 m and PE2 at 2.9 m, totes 0.4 m long. x runs along the belt from
the tail pulley (x = 0) to the head pulley (x = 3); +y is the operator side.

The parts are the ones a real belt conveyor has: slotted aluminium profiles
(the cross-section is drawn, slots and all), bolted leg brackets, flanged
bearings on the pulley shafts, levelling feet, a cable tray with the sensor
and motor cables running to a control cabinet, and a floor cable ramp to the
operator station. Small static parts are merged per material (Fasteners,
Cables, ...) so the page draws them in a few calls.

Objects the web page moves or recolours, by name:
  C1_Belt, C2_Belt          belt loops; u of their UVs is metres along the belt
  C1_PulleyTail/Head, C2_PulleyTail/Head   rotate about their own y axis
  Y3_Gate                   infeed stop blade; raised = blocking
  PE1_Sensor, PE2_Sensor    photo-eye heads (beam drawn by the page)
  PE1_Reflector, PE2_Reflector
  Lamp_Green, Lamp_Red      stack light segments
  M1_Fan, M2_Fan            motor fans, turn while M1 / M2 run
  M1_Motor, M2_Motor, OP_Box   where the page puts alarm markers and labels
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
GX = -0.06               # release gate Y3, in the gap between the infeed and C1
PE_X = (0.3, 2.9)
TOTE = (0.40, 0.30, 0.20)
C2_X0, C2_LEN = 3.16, 1.3
TRAY_Y, TRAY_Z = FRAME_Y + 0.09, 0.40    # cable tray: centre y, bottom z
TRAY_X = (-1.32, C2_X0 + 0.32)          # cabinet to just past M2, under C2's first leg
CAB_X, CAB_Y = -1.45, FRAME_Y + 0.09      # control cabinet centre

MATS = {}
BATCHES = {}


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
    for m in material if isinstance(material, (list, tuple)) else [material]:
        me.materials.append(m)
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


# --- primitives as bmesh, centred on the origin ---

AXIS = {"x": Matrix.Rotation(math.pi / 2, 4, "Y"), "y": Matrix.Rotation(-math.pi / 2, 4, "X"), "z": Matrix()}


def bm_box(size):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bmesh.ops.scale(bm, vec=Vector(size), verts=bm.verts)
    return bm


def bm_cyl(r, length, axis="z", segs=24, r2=None):
    bm = bmesh.new()
    bmesh.ops.create_cone(bm, cap_ends=True, segments=segs, radius1=r, radius2=r if r2 is None else r2, depth=length)
    bmesh.ops.transform(bm, matrix=AXIS[axis], verts=bm.verts)
    return bm


def bm_torus(R, r, segs=16, rsegs=8):
    """Ring in the xz plane (axis y), for an eye bolt."""
    bm = bmesh.new()
    rings = []
    for i in range(segs):
        a = 2 * math.pi * i / segs
        c, s = math.cos(a), math.sin(a)
        rings.append([bm.verts.new(((R + r * math.cos(b)) * c, r * math.sin(b), (R + r * math.cos(b)) * s))
                      for b in (2 * math.pi * j / rsegs for j in range(rsegs))])
    for i in range(segs):
        for j in range(rsegs):
            a, b = rings[i], rings[(i + 1) % segs]
            bm.faces.new((a[j], b[j], b[(j + 1) % rsegs], a[(j + 1) % rsegs]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    return bm


def bm_prism(poly, length, axis, dark=()):
    """A 2D polygon (u, v) extruded `length` along axis, centred. Side faces of
    the segments in `dark` get material 1 (the inside of a profile's slots).
    axis x: (u, v) -> (y, z); y: (x, z); z: (x, y)."""
    def p3(u, v, t):
        return {"x": (t, u, v), "y": (u, t, v), "z": (u, v, t)}[axis]
    bm = bmesh.new()
    h = length / 2
    r0 = [bm.verts.new(p3(u, v, -h)) for u, v in poly]
    r1 = [bm.verts.new(p3(u, v, h)) for u, v in poly]
    n = len(poly)
    for i in range(n):
        j = (i + 1) % n
        f = bm.faces.new((r0[i], r0[j], r1[j], r1[i]))
        f.material_index = 1 if i in dark else 0
    bm.faces.new(r0)
    bm.faces.new(list(reversed(r1)))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    return bm


def slotted(a, b, slots=((0,), (0,), (0,), (0,)), scale=1.0, c=0.0015):
    """Cross-section of a slotted aluminium profile, 2a x 2b, with T-slots at the
    given positions along each edge (bottom, right, top, left; 0 = middle).
    Returns the polygon and the indices of the segments inside the slots."""
    w, W, d1, d = 0.008 * scale, 0.014 * scale, 0.0022 * scale, 0.0062 * scale
    corners = [Vector((-a, -b)), Vector((a, -b)), Vector((a, b)), Vector((-a, b))]
    pts, dark = [], set()
    for k in range(4):
        S, E = corners[k], corners[(k + 1) % 4]
        t = (E - S).normalized()
        n = Vector((-t.y, t.x))             # inward for a counter-clockwise outline
        pts.append(S + t * c)
        for s in sorted(slots[k]):
            m = (S + E) / 2 + t * s
            first = len(pts)
            pts += [m - t * w / 2, m - t * w / 2 + n * d1, m - t * W / 2 + n * d1, m - t * W / 2 + n * d,
                    m + t * W / 2 + n * d, m + t * W / 2 + n * d1, m + t * w / 2 + n * d1, m + t * w / 2]
            dark.update(range(first, first + 7))
        pts.append(E - t * c)
    return [(p.x, p.y) for p in pts], dark


# --- batches: many small parts merged into one object per group ---

def batch(name):
    if name not in BATCHES:
        BATCHES[name] = (bmesh.new(), [])
    return BATCHES[name]


def add(name, bm_part, matrix, material, smooth=False):
    """Add a bmesh primitive (consumed) to batch `name` at matrix, in material."""
    bm, mats = batch(name)
    if material not in mats:
        mats.append(material)
    idx = mats.index(material)
    me = bpy.data.meshes.new("tmp")
    bm_part.to_mesh(me)
    bm_part.free()
    me.transform(matrix)
    for p in me.polygons:
        # A prism's material index 1 (slot insides) follows its own material.
        if p.material_index == 1 and material is MATS["alu"]:
            if MATS["alu_slot"] not in mats:
                mats.append(MATS["alu_slot"])
            p.material_index = mats.index(MATS["alu_slot"])
        else:
            p.material_index = idx
        p.use_smooth = smooth and len(p.vertices) == 4
    bm.from_mesh(me)
    bpy.data.meshes.remove(me)


def flush_batches(coll):
    for name, (bm, mats) in BATCHES.items():
        me = bpy.data.meshes.new(name)
        bm.to_mesh(me)
        bm.free()
        for m in mats:
            me.materials.append(m)
        link(bpy.data.objects.new(name, me), coll)
    BATCHES.clear()


def T(loc, rot=None):
    m = Matrix.Translation(Vector(loc))
    return m @ rot.to_4x4() if rot is not None else m


def facing(d):
    """Rotation taking +y to direction d."""
    return Vector((0, 1, 0)).rotation_difference(Vector(d).normalized()).to_matrix()


def bolt(loc, d, size=1.0):
    """Hex bolt head with washer, its head pointing along d, seated at loc."""
    R = facing(d)
    add("Fasteners", bm_cyl(0.009 * size, 0.0015, "y", segs=12), T(Vector(loc) + R @ Vector((0, 0.00075, 0)), R), MATS["zinc"])
    add("Fasteners", bm_cyl(0.0068 * size, 0.0055 * size, "y", segs=6), T(Vector(loc) + R @ Vector((0, 0.0015 + 0.00275 * size, 0)), R),
        MATS["zinc"])


def foot(x, y, coll_name="Feet"):
    """Levelling foot: rubber pad, steel base, threaded stud, nut."""
    add(coll_name, bm_cyl(0.032, 0.008, "z", segs=24), T((x, y, 0.004)), MATS["rubber"], smooth=True)
    add(coll_name, bm_cyl(0.028, 0.006, "z", segs=24), T((x, y, 0.011)), MATS["zinc"], smooth=True)
    add(coll_name, bm_cyl(0.008, 0.05, "z", segs=12), T((x, y, 0.039)), MATS["zinc"], smooth=True)
    add(coll_name, bm_cyl(0.0125, 0.008, "z", segs=6), T((x, y, 0.03)), MATS["zinc"])


def profile(group, size, length, axis, loc, slots=None, caps=(True, True)):
    """A square slotted aluminium profile (size x size), one slot per face,
    with black end caps where `caps` says (low end, high end)."""
    poly, dark = slotted(size / 2, size / 2, slots or ((0,), (0,), (0,), (0,)), scale=size / 0.04)
    add(group, bm_prism(poly, length, axis, dark), T(loc), MATS["alu"])
    # black end caps
    for s, want in zip((-1, 1), caps):
        if not want:
            continue
        off = {"x": (s * (length / 2 + 0.0015), 0, 0), "y": (0, s * (length / 2 + 0.0015), 0), "z": (0, 0, s * (length / 2 + 0.0015))}[axis]
        cap = {"x": (0.003, size, size), "y": (size, 0.003, size), "z": (size, size, 0.003)}[axis]
        add(group, bm_box(cap), T(Vector(loc) + Vector(off)), MATS["cap"])


def cable(pts, r=0.0035, material=None, name="Cables"):
    """A cable through the points (bezier, auto handles), merged into a batch."""
    cu = bpy.data.curves.new("cable", "CURVE")
    cu.dimensions = "3D"
    cu.bevel_depth = r
    cu.bevel_resolution = 1
    cu.resolution_u = 6
    cu.use_fill_caps = True
    sp = cu.splines.new("BEZIER")
    sp.bezier_points.add(len(pts) - 1)
    for bp, p in zip(sp.bezier_points, pts):
        bp.co = p
        bp.handle_left_type = bp.handle_right_type = "AUTO"
    ob = bpy.data.objects.new("cable", cu)
    bpy.context.scene.collection.objects.link(ob)
    dg = bpy.context.evaluated_depsgraph_get()
    me = bpy.data.meshes.new_from_object(ob.evaluated_get(dg))
    bpy.data.objects.remove(ob)
    bpy.data.curves.remove(cu)
    bm = bmesh.new()
    bm.from_mesh(me)
    bpy.data.meshes.remove(me)
    add(name, bm, Matrix(), material or MATS["cable"], smooth=True)


# --- assemblies ---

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
    return finish(name, bm, coll, material, smooth=True)


def flange_bearing(x, y, z, side):
    """4-bolt square flange bearing on the outer face of a side frame."""
    y0 = y + side * 0.02                    # outer face of the profile
    add("Bearings", bm_box((0.086, 0.012, 0.086)), T((x, y0 + side * 0.006, z)), MATS["cast"])
    add("Bearings", bm_cyl(0.031, 0.022, "y", segs=24), T((x, y0 + side * 0.023, z)), MATS["cast"], smooth=True)
    add("Bearings", bm_cyl(0.004, 0.008, "y", segs=8), T((x, y0 + side * 0.023, z + 0.033), Matrix.Rotation(math.pi / 2, 3, "X")),
        MATS["zinc"])                       # grease nipple on top
    for dx in (-0.029, 0.029):
        for dz in (-0.029, 0.029):
            bolt((x + dx, y0 + side * 0.012, z + dz), (0, side, 0))


def conveyor_frame(prefix, x0, length, coll, legs):
    group = prefix + "_Frame"
    zc = BELT_TOP - 0.07
    for side, y in ((-1, -FRAME_Y), (1, FRAME_Y)):
        # 40 x 120 side profile, two slots on each side face
        poly, dark = slotted(0.02, 0.06, ((0,), (-0.03, 0.03), (0,), (-0.03, 0.03)))
        add(group, bm_prism(poly, length + 0.12, "x", dark), T((x0 + length / 2, y, zc)), MATS["alu"])
        for s in (-1, 1):
            add(group, bm_box((0.003, 0.04, 0.12)), T((x0 + length / 2 + s * (length / 2 + 0.0615), y, zc)), MATS["cap"])
    leg_h = zc - 0.06 - 0.06                # from the foot stud to the frame
    for k, lx in enumerate(legs):
        for side, y in ((-1, -FRAME_Y), (1, FRAME_Y)):
            profile(group, 0.04, leg_h, "z", (lx, y, 0.06 + leg_h / 2), caps=(False, False))
            foot(lx, y)
            # bracket plate bolting the leg to the side profile
            yp = y + side * (0.02 + 0.003)
            add(group, bm_box((0.09, 0.006, 0.19)), T((lx, yp, zc - 0.035)), MATS["zinc_plate"])
            for bz in (zc - 0.03, zc + 0.03):
                for bx in (lx - 0.03, lx + 0.03):
                    bolt((bx, yp + side * 0.003, bz), (0, side, 0))
            for bx in (lx - 0.03, lx + 0.03):
                bolt((bx, yp + side * 0.003, zc - 0.1), (0, side, 0))
        profile(group, 0.03, 2 * FRAME_Y - 0.04, "y", (lx, 0, 0.18), caps=(False, False))
    # slider bed under the top belt, between the pulleys
    box(f"{prefix}_Bed", (length - 0.12, BELT_W - 0.01, 0.008), (x0 + length / 2, 0, BELT_TOP - 0.0015 - 0.004),
        MATS["steel_dark"], coll, bevel=0)
    # return rollers under the bottom run of the belt
    rz = BELT_TOP - 2 * (PULLEY_R + BELT_T) - 0.022
    for rx in ([x0 + length / 2] if length < 2 else [x0 + length * 0.27, x0 + length * 0.73]):
        add(group, bm_cyl(0.02, BELT_W + 0.01, "y", segs=20), T((rx, 0, rz)), MATS["steel"], smooth=True)
        add(group, bm_cyl(0.006, 2 * FRAME_Y - 0.04, "y", segs=6), T((rx, 0, rz)), MATS["zinc"])
    for end, px in (("Tail", x0), ("Head", x0 + length)):
        pz = BELT_TOP - BELT_T - PULLEY_R
        # the belt is drawn as its outer surface: the pulley reaches just inside it
        p = cyl(f"{prefix}_Pulley{end}", PULLEY_R + BELT_T - 0.0015, BELT_W + 0.02, "y", (px, 0, pz), MATS["steel"], coll, segs=32)
        # shaft through both bearings, with a key on each end, so the turning shows
        cyl(f"{prefix}_Shaft{end}", 0.012, 2 * (FRAME_Y + 0.066), "y", (0, 0, 0), MATS["steel"], coll, segs=16).parent = p
        for s in (-1, 1):
            box(f"{prefix}_Key{end}{'L' if s < 0 else 'R'}", (0.006, 0.014, 0.005), (0, s * (FRAME_Y + 0.057), 0.013),
                MATS["key"], coll, bevel=0).parent = p
            flange_bearing(px, s * FRAME_Y, pz, s)


def tote(coll):
    """A plastic stacking crate: tapered walls, rim, ribs, handle holes and a
    label holder. Origin at its leading bottom edge."""
    L, W, H = TOTE
    taper = 0.006
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    bmesh.ops.scale(bm, vec=Vector((L, W, H)), verts=bm.verts)
    bmesh.ops.translate(bm, vec=Vector((-L / 2, 0, H / 2)), verts=bm.verts)
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.normal.z > 0.9], context="FACES_ONLY")
    for v in bm.verts:
        if v.co.z < 0.01:
            v.co.x = -L / 2 + (v.co.x + L / 2) * (1 - 2 * taper / L)
            v.co.y *= 1 - 2 * taper / W
    shell = finish("Tote", bm, coll, [MATS["tote"], MATS["label"]], loc=(0, 0, BELT_TOP))
    sol = shell.modifiers.new("Solidify", "SOLIDIFY")
    sol.thickness = 0.005
    sol.offset = -1
    sol.use_even_offset = True
    cut = box("Tote_CutHandles", (L + 0.04, 0.11, 0.03), (-L / 2, 0, BELT_TOP + H - 0.042), MATS["tote"], coll, bevel=0)
    cut.modifiers.clear()
    cut.display_type = "WIRE"
    cut.hide_render = True
    bo = shell.modifiers.new("Handles", "BOOLEAN")
    bo.object = cut
    bo.solver = "EXACT"
    b = shell.modifiers.new("Bevel", "BEVEL")
    b.width = 0.002
    b.segments = 2
    b.limit_method = "ANGLE"
    b.use_clamp_overlap = True
    b.harden_normals = True
    shell.data.shade_smooth()
    shell.modifiers.new("WeightedNormal", "WEIGHTED_NORMAL").keep_sharp = True

    parts = []
    # rim: a flat frame round the top edge
    bm = bmesh.new()
    def rect(hl, hw, z):
        return [bm.verts.new((-L / 2 + sx * hl, sy * hw, z)) for sx, sy in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    o0, o1 = rect(L / 2 + 0.004, W / 2 + 0.004, H - 0.014), rect(L / 2 + 0.004, W / 2 + 0.004, H + 0.002)
    i0, i1 = rect(L / 2 - 0.004, W / 2 - 0.004, H - 0.014), rect(L / 2 - 0.004, W / 2 - 0.004, H + 0.002)
    for k in range(4):
        j = (k + 1) % 4
        for a, b_ in ((o0, o1), (i1, i0), (o1, i1), (i0, o0)):
            bm.faces.new((a[k], a[j], b_[j], b_[k]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    parts.append(finish("Tote_Rim", bm, coll, MATS["tote"], loc=(0, 0, BELT_TOP), bevel=0.0015))
    # vertical ribs on the long sides, leaning with the wall
    lean = math.atan2(taper, H)
    for s in (-1, 1):
        for f in (0.1, 0.3, 0.7, 0.9):
            y = s * (W / 2 - taper / 2 + 0.003)
            r = box(f"Tote_Rib{s}{f}", (0.008, 0.007, H - 0.03), (-L * f, y, BELT_TOP + 0.008 + (H - 0.03) / 2), MATS["tote"], coll,
                    bevel=0.0015)
            r.rotation_euler = (-s * lean, 0, 0)
            parts.append(r)
    # label holder on the operator side
    parts.append(box("Tote_Label", (0.1, 0.003, 0.05), (-L / 2, W / 2 - taper * 0.3 + 0.0015, BELT_TOP + H - 0.06), MATS["label"],
                     coll, bevel=0.0008))
    parts[-1].rotation_euler = (-lean, 0, 0)

    bpy.context.view_layer.update()
    for o in [shell] + parts:
        for m in [m.name for m in o.modifiers]:
            with bpy.context.temp_override(object=o, active_object=o, selected_objects=[o], selected_editable_objects=[o]):
                assert bpy.ops.object.modifier_apply(modifier=m) == {"FINISHED"}
    bpy.data.objects.remove(cut)
    with bpy.context.temp_override(object=shell, active_object=shell, selected_objects=[shell] + parts,
                                   selected_editable_objects=[shell] + parts):
        assert bpy.ops.object.join() == {"FINISHED"}
    return shell


def box(name, size, loc, material, coll, bevel=0.002):
    return finish(name, bm_box(size), coll, material, loc, bevel=min(bevel, min(size) * 0.3))


def cyl(name, r, length, axis, loc, material, coll, segs=24, bevel=0.0, r2=None):
    """Cylinder (or cone, r2) centred on loc, along axis 'x', 'y' or 'z'."""
    ob = finish(name, bm_cyl(r, length, axis, segs, r2), coll, material, loc, bevel=bevel)
    # Smooth the round side, keep the caps flat.
    for p in ob.data.polygons:
        p.use_smooth = len(p.vertices) == 4
    return ob


def gearmotor(prefix, gx, d, coll):
    """Shaft-mounted gear motor on the operator-side end of the pulley shaft at
    x = gx; the motor runs under the belt towards d (-1: -x, +1: +x).
    Returns the gearbox centre on the shaft (x, y, z)."""
    gy, gz = FRAME_Y + 0.11, BELT_TOP - BELT_T - PULLEY_R
    X = lambda dx: gx + d * dx
    fins = prefix + "_Fins"
    box(f"{prefix}_Gearbox", (0.16, 0.11, 0.2), (X(0.03), gy, gz - 0.04), MATS["gearbox"], coll, bevel=0.01)
    box(f"{prefix}_TorqueArm", (0.03, 0.035, 0.16), (X(0.07), FRAME_Y + 0.0375, gz - 0.13), MATS["steel_dark"], coll, bevel=0.002)
    bolt((X(0.07), FRAME_Y + 0.055, gz - 0.19), (0, 1, 0))
    cyl(f"{prefix}_Flange", 0.07, 0.03, "x", (X(0.125), gy, gz - 0.1), MATS["gearbox"], coll, segs=32, bevel=0.003)
    cyl(f"{prefix}_Motor", 0.062, 0.2, "x", (X(0.24), gy, gz - 0.1), MATS["motor"], coll, segs=32)
    for i in range(16):                 # cooling fins
        a = 2 * math.pi * i / 16
        if abs(math.sin(a) - 1) < 0.2:
            continue                    # under the terminal box
        r = Matrix.Rotation(a + math.pi / 2, 3, "X")
        add(fins, bm_box((0.18, 0.005, 0.011)), T((X(0.24), gy + 0.067 * math.cos(a), gz - 0.1 + 0.067 * math.sin(a)), r),
            MATS["motor"])
    cyl(f"{prefix}_FanCover", 0.066, 0.05, "x", (X(0.365), gy, gz - 0.1), MATS["gearbox"], coll, segs=32, bevel=0.004)
    fan = cyl(f"{prefix}_Fan", 0.05, 0.004, "x", (X(0.392), gy, gz - 0.1), MATS["cap"], coll, segs=6)
    box(f"{prefix}_FanBlade", (0.008, 0.09, 0.012), (0, 0, 0), MATS["cap"], coll, bevel=0).parent = fan
    box(f"{prefix}_TerminalBox", (0.08, 0.07, 0.04), (X(0.22), gy, gz - 0.1 + 0.075), MATS["gearbox"], coll, bevel=0.004)
    box(f"{prefix}_TerminalLid", (0.084, 0.074, 0.006), (X(0.22), gy, gz - 0.1 + 0.098), MATS["gearbox"], coll, bevel=0.002)
    for dx in (-0.035, 0.035):
        for dy in (-0.03, 0.03):
            bolt((X(0.22) + dx, gy + dy, gz - 0.1 + 0.101), (0, 0, 1), size=0.55)
    cyl(f"{prefix}_Gland", 0.009, 0.02, "y", (X(0.2), gy + 0.045, gz - 0.1 + 0.075), MATS["cap"], coll, segs=12)
    add(fins, bm_torus(0.014, 0.004, 16, 8), T((X(0.03), gy, gz + 0.08)), MATS["zinc"], smooth=True)   # eye bolt
    add(fins, bm_cyl(0.005, 0.02, "z", segs=8), T((X(0.03), gy, gz + 0.065)), MATS["zinc"])
    box(f"{prefix}_Nameplate", (0.07, 0.0015, 0.045), (X(0.04), gy + 0.0558, gz - 0.06), MATS["plate"], coll, bevel=0.0005)
    return gx, gy, gz


def build():
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o)
    scene = bpy.context.scene
    scene.unit_settings.system = "METRIC"
    coll = scene.collection

    mat("alu", srgb("#c3c7cb"), metal=1.0, rough=0.38)
    mat("alu_slot", srgb("#5d6267"), metal=0.8, rough=0.55)
    mat("cap", srgb("#1e2022"), rough=0.6)
    mat("steel", srgb("#a3a8ad"), metal=1.0, rough=0.3)
    mat("steel_dark", srgb("#4b5056"), metal=0.6, rough=0.5)
    mat("zinc", srgb("#c9cdd2"), metal=1.0, rough=0.32)
    mat("zinc_plate", srgb("#aeb3b8"), metal=0.9, rough=0.42)
    mat("cast", srgb("#3b4045"), metal=0.2, rough=0.55)
    mat("key", srgb("#c8a640"), metal=0.8, rough=0.35)
    mat("rubber", srgb("#1d1f21"), rough=0.85)
    mat("belt", srgb("#26292c"), rough=0.75)
    mat("motor", srgb("#6f7d8a"), metal=0.2, rough=0.45)
    mat("gearbox", srgb("#56606a"), metal=0.3, rough=0.5)
    mat("sensor", srgb("#3a3f44"), rough=0.4)
    mat("sensor_cap", srgb("#d9a400"), rough=0.4)
    mat("lens", srgb("#101214"), rough=0.1)
    mat("reflector", srgb("#b8402c"), rough=0.25)
    mat("tote", srgb("#56708a"), rough=0.6)
    mat("label", srgb("#e9e9e4"), rough=0.6)
    mat("panel", srgb("#d6d8da"), rough=0.5)
    mat("cabinet", srgb("#c9ccc8"), rough=0.45)
    mat("gate", srgb("#e0a526"), metal=0.3, rough=0.45)
    mat("btn_green", srgb("#2f8f46"), rough=0.35)
    mat("btn_red", srgb("#c22b23"), rough=0.35)
    mat("collar", srgb("#e8c21b"), rough=0.4)
    mat("lamp_green", srgb("#1f5c33"), rough=0.2, emit=srgb("#3cff7a"))
    mat("lamp_red", srgb("#5c1f1f"), rough=0.2, emit=srgb("#ff3b30"))
    mat("cable", srgb("#202224"), rough=0.55)
    mat("cable_grey", srgb("#7b8288"), rough=0.5)
    mat("tube", srgb("#2f6fc0"), rough=0.35)
    mat("tray", srgb("#b3b8bd"), metal=0.85, rough=0.45)
    mat("ramp", srgb("#e0b21a"), rough=0.75)
    mat("plate", srgb("#d0d4d8"), metal=0.9, rough=0.3)

    # --- C1: the 3 m belt conveyor ---
    conveyor_frame("C1", 0.0, BELT_LEN, coll, legs=(0.18, 1.5, 2.82))
    belt_loop("C1_Belt", 0.0, BELT_LEN, coll, MATS["belt"])

    # side guides keep the totes centred: aluminium rail with a white wear
    # strip, on round posts clamped into the top slot of the side profile
    for side, y in ((-1, -0.172), (1, 0.172)):
        add("C1_Guides", bm_box((BELT_LEN - 0.1, 0.01, 0.035)), T((BELT_LEN / 2, y + side * 0.004, BELT_TOP + 0.06)), MATS["alu"])
        add("C1_Guides", bm_box((BELT_LEN - 0.1, 0.006, 0.03)), T((BELT_LEN / 2, y - side * 0.004, BELT_TOP + 0.06)), MATS["label"])
        for bx_ in (0.25, 1.05, 1.95, 2.75):
            yb = (abs(y) + FRAME_Y) / 2 * side
            add("C1_Guides", bm_cyl(0.006, FRAME_Y - abs(y) + 0.005, "y", segs=12), T((bx_, yb, BELT_TOP + 0.06)), MATS["steel"], smooth=True)
            add("C1_Guides", bm_box((0.026, 0.02, 0.026)), T((bx_, side * (FRAME_Y - 0.002), BELT_TOP + 0.06)), MATS["cast"])
            add("C1_Guides", bm_cyl(0.006, 0.095, "z", segs=12), T((bx_, side * (FRAME_Y - 0.002), BELT_TOP + 0.0125)), MATS["steel"],
                smooth=True)
            add("C1_Guides", bm_cyl(0.007, 0.012, "y", segs=6), T((bx_, side * (FRAME_Y + 0.014), BELT_TOP + 0.06)), MATS["cap"])

    # --- photo-eyes: retro-reflective, sensor on the operator side ---
    for k, px in enumerate(PE_X, 1):
        zb = BELT_TOP + 0.05
        for side, sgn in (("Sensor", 1), ("Reflector", -1)):
            y = sgn * (FRAME_Y + 0.045)
            add("PE_Mounts", bm_cyl(0.006, zb - (BELT_TOP - 0.1) + 0.03, "z", segs=12),
                T((px, y, (zb + BELT_TOP - 0.1) / 2 + 0.015)), MATS["steel"], smooth=True)
            zc = BELT_TOP - 0.07
            add("PE_Mounts", bm_box((0.03, 0.006, 0.075)), T((px, sgn * (FRAME_Y + 0.023), zc - 0.0055)), MATS["zinc_plate"])
            add("PE_Mounts", bm_box((0.03, 0.029, 0.006)), T((px, sgn * (FRAME_Y + 0.0405), BELT_TOP - 0.103)), MATS["zinc_plate"])
            add("PE_Mounts", bm_box((0.02, 0.024, 0.02)), T((px, y, zb - 0.012)), MATS["cast"])
            bolt((px, sgn * (FRAME_Y + 0.026), zc + 0.03), (0, sgn, 0), size=0.7)
        s = box(f"PE{k}_Sensor", (0.032, 0.022, 0.05), (px, FRAME_Y + 0.025, zb), MATS["sensor"], coll, bevel=0.003)
        cyl(f"PE{k}_Lens", 0.008, 0.004, "y", (0, -0.012, 0.006), MATS["lens"], coll, segs=16).parent = s
        box(f"PE{k}_Cap", (0.033, 0.023, 0.008), (0, 0, 0.025), MATS["sensor_cap"], coll, bevel=0.002).parent = s
        cyl(f"PE{k}_Connector", 0.006, 0.014, "z", (0, 0, -0.032), MATS["zinc"], coll, segs=12).parent = s
        box(f"PE{k}_Reflector", (0.05, 0.006, 0.05), (px, -(FRAME_Y + 0.031), zb), MATS["reflector"], coll, bevel=0.002)

    # --- M1: shaft-mounted gear motor at C1's head pulley, operator side ---
    gx, gy, gz = gearmotor("M1", BELT_LEN, -1, coll)
    # --- M2: the same gear motor on C2's tail pulley, at the C1/C2 junction,
    # turned round so it hangs under C2 next to C2's first leg ---
    m2x, m2y, m2z = gearmotor("M2", C2_X0, 1, coll)

    # --- infeed: gravity roller table with the release gate Y3 ---
    ix0, ix1 = -1.0, -0.07
    t = 0.003
    for side, y in ((-1, -FRAME_Y), (1, FRAME_Y)):
        a, h, f = 0.015, 0.035, 0.03       # C channel, web outside, flanges in
        u = [-a, -a + f, -a + f, -a + t, -a + t, -a + f, -a + f, -a]
        v = [-h, -h, -h + t, -h + t, h - t, h - t, h, h]
        poly = [(-uu if side > 0 else uu, vv) for uu, vv in zip(u, v)]
        add("IN_Frame", bm_prism(poly, ix1 - ix0, "x"), T(((ix0 + ix1) / 2, y, BELT_TOP - 0.045)), MATS["zinc_plate"])
        for k, lx in enumerate((ix0 + 0.08, ix1 - 0.08)):
            profile("IN_Frame", 0.035, BELT_TOP - 0.08 - 0.06, "z", (lx, y, 0.06 + (BELT_TOP - 0.08 - 0.06) / 2), caps=(False, False))
            foot(lx, y)
            add("IN_Frame", bm_box((0.05, 0.004, 0.09)), T((lx, y + side * 0.0195, BELT_TOP - 0.08)), MATS["zinc_plate"])
            for bz in (BELT_TOP - 0.105, BELT_TOP - 0.055):
                bolt((lx, y + side * 0.0215, bz), (0, side, 0), size=0.8)
    n = 12
    for k in range(n):
        rx = ix0 + 0.06 + k * (ix1 - ix0 - 0.1) / (n - 1)
        add("IN_Rollers", bm_cyl(0.024, 2 * FRAME_Y - 0.035, "y", segs=20), T((rx, 0, BELT_TOP - 0.024)), MATS["steel"], smooth=True)
        add("IN_Rollers", bm_cyl(0.0058, 2 * FRAME_Y + 0.036, "y", segs=6), T((rx, 0, BELT_TOP - 0.024)), MATS["zinc"])
    for k, lx in enumerate((ix0 + 0.08, ix1 - 0.08)):
        profile("IN_Frame", 0.03, 2 * FRAME_Y - 0.035, "y", (lx, 0, 0.2), caps=(False, False))
    # gate: blade lifts 60 mm out of the gap between infeed and belt, on a
    # pneumatic cylinder hung from the C1 side profiles
    # GX is clear of the tail pulley and its belt (radius 0.051 round x = 0)
    cyl("Y3_Cylinder", 0.02, 0.1, "z", (GX, 0, BELT_TOP - 0.16), MATS["steel"], coll, segs=24)
    for dz in (-0.055, 0.055):
        add("Y3_Parts", bm_box((0.044, 0.044, 0.014)), T((GX, 0, BELT_TOP - 0.16 + dz)), MATS["cast"])
    add("Y3_Parts", bm_cyl(0.006, 0.04, "z", segs=12), T((GX, 0, BELT_TOP - 0.1)), MATS["steel"], smooth=True)
    for dz in (-0.045, 0.045):          # air fittings
        add("Y3_Parts", bm_cyl(0.0045, 0.02, "y", segs=8), T((GX, 0.032, BELT_TOP - 0.16 + dz)), MATS["zinc"])
    box("Y3_Mount", (0.03, 2 * FRAME_Y - 0.03, 0.02), (GX, 0, BELT_TOP - 0.23), MATS["steel_dark"], coll, bevel=0.001)
    hx, hz0, hz1 = -0.052, BELT_TOP - 0.23, zc_frame() - 0.02   # hanger top stays under the pulley and belt
    for s in (-1, 1):                   # hangers from the mount up to the side profiles
        add("Y3_Parts", bm_box((0.016, 0.006, hz1 - hz0)), T((hx, s * (FRAME_Y - 0.023), (hz0 + hz1) / 2)), MATS["zinc_plate"])
        for bz in (zc_frame() - 0.03, BELT_TOP - 0.215):
            bolt((hx, s * (FRAME_Y - 0.026), bz), (0, -s, 0), size=0.8)
    # valve with a solenoid coil on the mount, operator side
    add("Y3_Parts", bm_box((0.03, 0.05, 0.03)), T((GX, 0.17, BELT_TOP - 0.205)), MATS["cast"])
    add("Y3_Parts", bm_box((0.026, 0.03, 0.035)), T((GX, 0.17, BELT_TOP - 0.172)), MATS["cap"])
    g = box("Y3_Gate", (0.012, 0.36, 0.08), (GX, 0, BELT_TOP - 0.05), MATS["gate"], coll, bevel=0.002)
    for dz in (-0.045, 0.045):
        ex = GX + (0.008 if dz > 0 else -0.008)     # the two tubes enter the valve side by side
        cable([(GX, 0.042, BELT_TOP - 0.16 + dz), (GX, 0.08, BELT_TOP - 0.16 + dz * 0.6), (ex, 0.13, BELT_TOP - 0.2),
               (ex, 0.145, BELT_TOP - 0.205)], r=0.003, material=MATS["tube"])

    # --- C2: downstream conveyor ---
    conveyor_frame("C2", C2_X0, C2_LEN, coll, legs=(C2_X0 + 0.18, C2_X0 + C2_LEN - 0.18))
    belt_loop("C2_Belt", C2_X0, C2_LEN, coll, MATS["belt"])

    # --- operator station: pushbuttons and a two-lamp stack light ---
    sx, sy = -0.55, FRAME_Y + 0.45
    box("OP_Base", (0.25, 0.25, 0.012), (sx, sy, 0.006), MATS["steel_dark"], coll, bevel=0.002)
    for dx in (-0.1, 0.1):
        for dy in (-0.1, 0.1):
            bolt((sx + dx, sy + dy, 0.012), (0, 0, 1))
    profile("OP_Stand", 0.05, 1.25 - 0.012, "z", (sx, sy, 0.012 + (1.25 - 0.012) / 2), caps=(False, True))
    # the box hangs on the aisle side of its stand, buttons towards the aisle:
    # the operator faces the panel with the line behind it
    by = sy + 0.07
    pb = box("OP_Box", (0.2, 0.09, 0.26), (sx, by, 1.12), MATS["panel"], coll, bevel=0.006)
    face_y = by + 0.045
    cyl("OP_Start", 0.016, 0.02, "y", (sx, face_y + 0.006, 1.19), MATS["btn_green"], coll, segs=24, bevel=0.002)
    cyl("OP_Stop", 0.016, 0.02, "y", (sx, face_y + 0.006, 1.13), MATS["btn_red"], coll, segs=24, bevel=0.002)
    cyl("OP_EstopCollar", 0.034, 0.008, "y", (sx, face_y + 0.004, 1.05), MATS["collar"], coll, segs=32)
    cyl("OP_Estop", 0.024, 0.03, "y", (sx, face_y + 0.02, 1.05), MATS["btn_red"], coll, segs=32, bevel=0.006)
    for z in (1.19, 1.13):
        add("OP_Stand", bm_box((0.05, 0.0015, 0.012)), T((sx, face_y + 0.0008, z + 0.027)), MATS["label"])
    add("OP_Stand", bm_cyl(0.008, 0.016, "z", segs=12), T((sx, by, 1.12 - 0.138)), MATS["cap"])     # gland
    cyl("SL_Pole", 0.012, 0.2, "z", (sx, sy, 1.353), MATS["alu"], coll, segs=16)
    cyl("SL_Base", 0.035, 0.03, "z", (sx, sy, 1.465), MATS["cap"], coll, segs=32, bevel=0.003)
    cyl("Lamp_Green", 0.033, 0.07, "z", (sx, sy, 1.515), MATS["lamp_green"], coll, segs=32)
    cyl("SL_Ring", 0.035, 0.008, "z", (sx, sy, 1.554), MATS["cap"], coll, segs=32)
    cyl("Lamp_Red", 0.033, 0.07, "z", (sx, sy, 1.593), MATS["lamp_red"], coll, segs=32)
    cyl("SL_Cap", 0.035, 0.02, "z", (sx, sy, 1.638), MATS["cap"], coll, segs=32, bevel=0.004)

    # --- control cabinet on a stand, at the start of the cable tray ---
    cz0, ch = 0.55, 0.6
    box("CAB_Body", (0.4, 0.21, ch), (CAB_X, CAB_Y, cz0 + ch / 2), MATS["cabinet"], coll, bevel=0.006)
    box("CAB_Door", (0.38, 0.006, ch - 0.02), (CAB_X, CAB_Y + 0.108, cz0 + ch / 2), MATS["cabinet"], coll, bevel=0.003)
    add("CAB_Parts", bm_box((0.016, 0.022, 0.09)), T((CAB_X + 0.16, CAB_Y + 0.12, cz0 + ch / 2)), MATS["cap"])       # handle
    for z in (cz0 + 0.08, cz0 + ch - 0.08):
        add("CAB_Parts", bm_cyl(0.007, 0.05, "z", segs=12), T((CAB_X - 0.195, CAB_Y + 0.11, z)), MATS["cap"], smooth=True)
    add("CAB_Parts", bm_box((0.12, 0.003, 0.08)), T((CAB_X - 0.06, CAB_Y + 0.112, cz0 + 0.12)), MATS["cap"])           # vent
    for i in range(5):
        add("CAB_Parts", bm_box((0.11, 0.004, 0.004)), T((CAB_X - 0.06, CAB_Y + 0.1135, cz0 + 0.092 + i * 0.014)), MATS["cabinet"])
    box("CAB_Plate", (0.09, 0.0015, 0.03), (CAB_X - 0.06, CAB_Y + 0.1115, cz0 + ch - 0.07), MATS["label"], coll, bevel=0.0005)
    for lx in (CAB_X - 0.15, CAB_X + 0.15):
        profile("CAB_Stand", 0.04, cz0 + 0.3 - 0.06, "z", (lx, CAB_Y - 0.125, 0.06 + (cz0 + 0.3 - 0.06) / 2), caps=(False, True))
        foot(lx, CAB_Y - 0.125)
    for z in (cz0 + 0.06, cz0 + 0.27):
        profile("CAB_Stand", 0.04, 0.26, "x", (CAB_X, CAB_Y - 0.125, z), caps=(False, False))
    for i in range(6):                  # cable glands under the cabinet
        add("CAB_Parts", bm_cyl(0.008, 0.018, "z", segs=12), T((CAB_X + 0.1 - i * 0.03, CAB_Y + 0.02, cz0 - 0.009)), MATS["cap"])

    # --- cable tray on the operator side, from the cabinet to the motor ---
    tw, th, tt = 0.1, 0.045, 0.0015
    u = [-tw / 2, tw / 2, tw / 2, tw / 2 - tt, tw / 2 - tt, -tw / 2 + tt, -tw / 2 + tt, -tw / 2]
    v = [0, 0, th, th, tt, tt, th, th]
    add("Tray", bm_prism(list(zip(u, v)), TRAY_X[1] - TRAY_X[0], "x"), T(((TRAY_X[0] + TRAY_X[1]) / 2, TRAY_Y, TRAY_Z)), MATS["tray"])
    for lx, ly in ((0.18, FRAME_Y), (1.5, FRAME_Y), (2.82, FRAME_Y), (C2_X0 + 0.18, FRAME_Y), (-0.92, FRAME_Y), (-0.15, FRAME_Y)):
        w = 0.02 if lx > 0 else 0.0175
        add("Tray", bm_box((0.03, TRAY_Y + tw / 2 - ly - w - 0.004, 0.005)), T((lx, (ly + w + 0.004 + TRAY_Y + tw / 2) / 2, TRAY_Z - 0.0025)),
            MATS["zinc_plate"])
        add("Tray", bm_box((0.03, 0.004, 0.07)), T((lx, ly + w + 0.002, TRAY_Z - 0.03)), MATS["zinc_plate"])
        bolt((lx, ly + w + 0.004, TRAY_Z - 0.045), (0, 1, 0), size=0.8)

    # --- cables: each from its device down into the tray and on to the cabinet ---
    floor_z = TRAY_Z + tt + 0.0055
    def to_cabinet(x, dy, drop):
        """Points from the tray entry at x along the tray to a cabinet gland."""
        y = TRAY_Y + dy
        gx_ = CAB_X + 0.1 - drop * 0.03
        return [(x, y, floor_z + 0.02), (x - 0.08, y, floor_z), (TRAY_X[0] + 0.25, y, floor_z),
                (TRAY_X[0] + 0.08, y, floor_z + 0.01), (gx_, CAB_Y + 0.02, cz0 - 0.06), (gx_, CAB_Y + 0.02, cz0 - 0.018)]
    for k, px in enumerate(PE_X):
        dy = -0.02 + k * 0.01
        if px > gx - 0.4:
            # PE2 sits over M1's gearbox: out over the motor flange, in the gap
            # before the gearbox, then down outside the flange into the tray
            pts = [(px, FRAME_Y + 0.025, BELT_TOP + 0.01), (px - 0.025, FRAME_Y + 0.04, BELT_TOP - 0.03),
                   (px - 0.03, gy + 0.03, gz + 0.005), (px - 0.03, gy + 0.1, gz - 0.06), (px - 0.03, gy + 0.09, 0.52),
                   (px - 0.03, TRAY_Y + dy, floor_z + 0.06)] + to_cabinet(px - 0.02, dy, k)[1:]
        else:
            pts = [(px, FRAME_Y + 0.025, BELT_TOP + 0.05 - 0.04), (px + 0.03, FRAME_Y + 0.035, BELT_TOP - 0.02), (px + 0.05, FRAME_Y + 0.065, 0.6),
                   (px + 0.05, TRAY_Y + dy, floor_z + 0.08)] + to_cabinet(px + 0.02, dy, k)[1:]
        cable(pts, material=MATS["cable_grey"])
    cable([(gx - 0.2, gy + 0.055, gz - 0.025), (gx - 0.2, gy + 0.085, gz - 0.05), (gx - 0.22, TRAY_Y + 0.02, 0.55),
           (gx - 0.25, TRAY_Y + 0.02, floor_z + 0.05)] + to_cabinet(gx - 0.3, 0.02, 2)[1:], r=0.005)
    # M2: down from its terminal box, outside the motor, into the tray below it
    cable([(m2x + 0.2, m2y + 0.055, m2z - 0.025), (m2x + 0.2, m2y + 0.088, m2z - 0.05), (m2x + 0.19, m2y + 0.1, 0.53),
           (m2x + 0.18, TRAY_Y + 0.055, 0.495), (m2x + 0.17, TRAY_Y + 0.035, floor_z + 0.03)]
          + to_cabinet(m2x + 0.12, 0.035, 5)[1:], r=0.005)
    cable([(GX, 0.17, BELT_TOP - 0.22), (GX, 0.2, BELT_TOP - 0.27), (-0.05, TRAY_Y - 0.01, floor_z + 0.06)]
          + to_cabinet(-0.07, 0.005, 3)[1:])
    # operator station: down inside its stand, then under a floor ramp to the cabinet
    a = Vector((sx - 0.02, sy - 0.17, 0)); b = Vector((CAB_X + 0.05, CAB_Y + 0.13, 0))
    d = b - a
    ang = math.atan2(d.y, d.x)
    add("Ramp", bm_prism([(-0.06, 0), (0.06, 0), (0.035, 0.018), (-0.035, 0.018)], d.length, "x"),
        T(((a + b) / 2).to_tuple(), Matrix.Rotation(ang, 3, "Z")), MATS["ramp"])
    cable([(sx, sy - 0.03, 0.012), (sx - 0.01, sy - 0.1, 0.012), (b.x + 0.02, b.y + 0.0, 0.012), (b.x - 0.02, b.y - 0.05, 0.05),
           (CAB_X + 0.1 - 4 * 0.03, CAB_Y + 0.02, cz0 - 0.1), (CAB_X + 0.1 - 4 * 0.03, CAB_Y + 0.02, cz0 - 0.018)], r=0.005)

    shell = tote(coll)
    flush_batches(coll)
    return []


def zc_frame():
    return BELT_TOP - 0.07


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
