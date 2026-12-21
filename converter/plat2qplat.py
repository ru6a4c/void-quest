#!/usr/bin/env python3
"""Convert a PC Beat Saber platform (.plat) into a Void .qplat.

Usage: plat2qplat.py input.plat [output.qplat] [--budget N] [--max-texture N] [--no-merge] [--no-decimate]
"""
from __future__ import annotations
import bisect
import io
import json
import math
import struct
import zlib
from pathlib import Path
import numpy as np
import UnityPy
from UnityPy.helpers.MeshHelper import MeshHandler
FORMAT_VERSION = 1
MAX_TEXTURE = 1024
TRIANGLE_BUDGET = 100000

def _box():
    v, n, uv, t = ([], [], [], [])
    faces = [((1, 0, 0), (0, 0, 1), (0, 1, 0)), ((-1, 0, 0), (0, 0, -1), (0, 1, 0)), ((0, 1, 0), (1, 0, 0), (0, 0, 1)), ((0, -1, 0), (1, 0, 0), (0, 0, -1)), ((0, 0, 1), (-1, 0, 0), (0, 1, 0)), ((0, 0, -1), (1, 0, 0), (0, 1, 0))]
    for nrm, u, w in faces:
        base = len(v)
        for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            v.append(tuple((0.5 * nrm[i] + 0.5 * a * u[i] + 0.5 * b * w[i] for i in range(3))))
            n.append(nrm)
            uv.append(((a + 1) / 2, (b + 1) / 2))
        t += [base, base + 2, base + 1, base, base + 3, base + 2]
    return (v, n, uv, t)

def _quad():
    v = [(-0.5, -0.5, 0), (0.5, -0.5, 0), (-0.5, 0.5, 0), (0.5, 0.5, 0)]
    return (v, [(0, 0, -1)] * 4, [(0, 0), (1, 0), (0, 1), (1, 1)], [0, 3, 1, 3, 0, 2])

def _plane():
    v, n, uv, t = ([], [], [], [])
    for z in range(11):
        for x in range(11):
            v.append((5 - x, 0, 5 - z))
            n.append((0, 1, 0))
            uv.append((1 - x / 10, 1 - z / 10))
    for z in range(10):
        for x in range(10):
            a = z * 11 + x
            t += [a, a + 1, a + 11, a + 1, a + 12, a + 11]
    return (v, n, uv, t)

def _lathe(profile, segments=24):
    v, n, uv, t = ([], [], [], [])
    rows = len(profile)
    for i, (r, y, ny) in enumerate(profile):
        for j in range(segments + 1):
            a = 2 * math.pi * j / segments
            x, z = (math.cos(a), math.sin(a))
            v.append((r * x, y, r * z))
            nr = math.sqrt(max(0.0, 1 - ny * ny))
            n.append((nr * x, ny, nr * z))
            uv.append((j / segments, i / (rows - 1)))
    for i in range(rows - 1):
        for j in range(segments):
            a, b = (i * (segments + 1) + j, (i + 1) * (segments + 1) + j)
            t += [a, b, a + 1, a + 1, b, b + 1]
    return (v, n, uv, t)

def _sphere():
    prof = []
    for i in range(17):
        th = math.pi * i / 16 - math.pi / 2
        prof.append((0.5 * math.cos(th), 0.5 * math.sin(th), math.sin(th)))
    return _lathe(prof)

def _cylinder():
    v, n, uv, t = _lathe([(0.5, -1, 0), (0.5, 1, 0)])
    for y, ny in ((1, 1), (-1, -1)):
        c = len(v)
        v.append((0, y, 0))
        n.append((0, ny, 0))
        uv.append((0.5, 0.5))
        for j in range(25):
            a = 2 * math.pi * j / 24
            v.append((0.5 * math.cos(a), y, 0.5 * math.sin(a)))
            n.append((0, ny, 0))
            uv.append((0.5 + 0.5 * math.cos(a), 0.5 + 0.5 * math.sin(a)))
        for j in range(24):
            t += [c, c + 2 + j, c + 1 + j] if ny > 0 else [c, c + 1 + j, c + 2 + j]
    return (v, n, uv, t)

def _capsule():
    prof = []
    for i in range(9):
        th = math.pi / 2 * i / 8 - math.pi / 2
        prof.append((0.5 * math.cos(th), -0.5 + 0.5 * math.sin(th), math.sin(th)))
    for i in range(9):
        th = math.pi / 2 * i / 8
        prof.append((0.5 * math.cos(th), 0.5 + 0.5 * math.sin(th), math.sin(th)))
    return _lathe(prof)
BUILTIN_MESHES = {10202: ('Cube', _box), 10206: ('Cylinder', _cylinder), 10207: ('Sphere', _sphere), 10208: ('Capsule', _capsule), 10209: ('Plane', _plane), 10210: ('Quad', _quad)}

class Blob:

    def __init__(self) -> None:
        self.buf = bytearray()

    def add(self, data: bytes) -> list[int]:
        while len(self.buf) % 4:
            self.buf.append(0)
        off = len(self.buf)
        self.buf += data
        return [off, len(data)]



def color(c) -> list[float]:
    if c is None:
        return [1.0, 1.0, 1.0, 1.0]
    if isinstance(c, dict):
        return [float(c.get(k, 1.0)) for k in ('r', 'g', 'b', 'a')]
    return [float(c.r), float(c.g), float(c.b), float(c.a)]

def saved_props(tt: dict) -> tuple[dict, dict, dict]:
    props = tt.get('m_SavedProperties', {})

    def as_dict(entries):
        out = {}
        for e in entries or []:
            if isinstance(e, (list, tuple)) and len(e) == 2:
                out[e[0]] = e[1]
            elif isinstance(e, dict) and 'first' in e:
                out[e['first']] = e['second']
        return out
    return (as_dict(props.get('m_TexEnvs')), as_dict(props.get('m_Floats')), as_dict(props.get('m_Colors')))

def curve_keys(c) -> list:
    return (c or {}).get('m_Curve') or []

def curve_at(c, t: float) -> float:
    keys = curve_keys(c)
    if not keys:
        return 1.0
    if t <= keys[0]['time']:
        return float(keys[0]['value'])
    for a, b in zip(keys, keys[1:]):
        if t <= b['time']:
            span = b['time'] - a['time']
            f = (t - a['time']) / span if span > 0 else 0.0
            return float(a['value'] + (b['value'] - a['value']) * f)
    return float(keys[-1]['value'])

def curve_mean(c) -> float:
    keys = curve_keys(c)
    return sum((curve_at(c, i / 8) for i in range(9))) / 9 if keys else 1.0

def minmax(c, default: float = 0.0) -> list[float]:
    if not isinstance(c, dict):
        return [default, default]
    s = float(c.get('scalar', default))
    state = c.get('minMaxState', 0)
    if state == 3:
        return sorted([float(c.get('minScalar', s)), s])
    if state == 1:
        v = s * curve_mean(c.get('maxCurve'))
        return [v, v]
    if state == 2:
        return sorted([s * curve_mean(c.get('minCurve')), s * curve_mean(c.get('maxCurve'))])
    return [s, s]

def gradient_at(g: dict, t: float) -> list[float]:
    def sample(times, values):
        if t <= times[0]:
            return values[0]
        for (ta, va), (tb, vb) in zip(zip(times, values), zip(times[1:], values[1:])):
            if t <= tb:
                f = (t - ta) / (tb - ta) if tb > ta else 0.0
                return va + (vb - va) * f
        return values[-1]
    nc, na = (max(1, g.get('m_NumColorKeys', 2)), max(1, g.get('m_NumAlphaKeys', 2)))
    keys = [g.get(f'key{i}', {}) for i in range(8)]
    ct = [g.get(f'ctime{i}', 0) / 65535 for i in range(nc)]
    at = [g.get(f'atime{i}', 0) / 65535 for i in range(na)]
    rgb = [sample(ct, [float(keys[i].get(ch, 1.0)) for i in range(nc)]) for ch in 'rgb']
    return rgb + [sample(at, [float(keys[i].get('a', 1.0)) for i in range(na)])]

def minmax_color(g) -> list[list[float]]:
    if not isinstance(g, dict):
        return [[1.0] * 4, [1.0] * 4]
    state = g.get('minMaxState', 0)
    if state == 1:
        c = gradient_at(g.get('maxGradient', {}), 0.0)
        return [c, c]
    if state == 2:
        return [color(g.get('minColor')), color(g.get('maxColor'))]
    if state == 3:
        return [gradient_at(g.get('minGradient', {}), 0.0), gradient_at(g.get('maxGradient', {}), 0.0)]
    if state == 4:
        return [gradient_at(g.get('maxGradient', {}), 0.0), gradient_at(g.get('maxGradient', {}), 1.0)]
    c = color(g.get('maxColor'))
    return [c, c]

LIFE_SAMPLES = 5

def color_over_life(g) -> list[list[float]] | None:
    if not isinstance(g, dict):
        return None
    state = g.get('minMaxState', 0)
    if state in (1, 3):
        grads = [g.get('maxGradient', {})] if state == 1 else [g.get('minGradient', {}), g.get('maxGradient', {})]
        out = []
        for i in range(LIFE_SAMPLES):
            t = i / (LIFE_SAMPLES - 1)
            cs = [gradient_at(gr, t) for gr in grads]
            out.append([sum((c[k] for c in cs)) / len(cs) for k in range(4)])
        return out
    lo, hi = minmax_color(g)
    c = [(a + b) / 2 for a, b in zip(lo, hi)]
    return None if c == [1.0, 1.0, 1.0, 1.0] else [c] * LIFE_SAMPLES

def size_over_life(c) -> list[float] | None:
    if not isinstance(c, dict) or c.get('minMaxState', 0) not in (1, 2):
        return None
    s = float(c.get('scalar', 1.0))
    curves = [c.get('maxCurve')] if c['minMaxState'] == 1 else [c.get('minCurve'), c.get('maxCurve')]
    return [s * sum((curve_at(cv, i / (LIFE_SAMPLES - 1)) for cv in curves)) / len(curves) for i in range(LIFE_SAMPLES)]

def qmul(a, b) -> list[float]:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx, aw * bz + ax * by - ay * bx + az * bw, aw * bw - ax * bx - ay * by - az * bz]

def euler_quat(e) -> list[float]:
    hx, hy, hz = (math.radians(float((e or {}).get(k, 0.0))) / 2 for k in 'xyz')
    qx = [math.sin(hx), 0.0, 0.0, math.cos(hx)]
    qy = [0.0, math.sin(hy), 0.0, math.cos(hy)]
    qz = [0.0, 0.0, math.sin(hz), math.cos(hz)]
    return qmul(qmul(qy, qx), qz)

def vec(v, default: float = 0.0) -> list[float]:
    return [float((v or {}).get(k, default)) for k in 'xyz']

def soft_dot():
    from PIL import Image
    n = 64
    img = Image.new('RGBA', (n, n))
    px = img.load()
    for y in range(n):
        for x in range(n):
            d = math.hypot((x + 0.5) / n * 2 - 1, (y + 0.5) / n * 2 - 1)
            a = max(0.0, 1.0 - d) ** 2
            px[x, y] = (255, 255, 255, int(a * 255))
    return img

ANIM_FPS = 30
MAX_ANIM_SECONDS = 120
IS_ACTIVE = zlib.crc32(b'm_IsActive')
ENABLED = zlib.crc32(b'm_Enabled')
TRANSFORM_DIMS = {1: 3, 2: 4, 3: 3, 4: 3}

def euler_quat_v(v) -> list[float]:
    return euler_quat({'x': v[0], 'y': v[1], 'z': v[2]})

class MuscleSampler:

    def __init__(self, tt: dict) -> None:
        mc = tt.get('m_MuscleClip', {})
        clip = mc.get('m_Clip', {}).get('data', {})
        sc, dc, cc = (clip.get('m_StreamedClip', {}), clip.get('m_DenseClip', {}), clip.get('m_ConstantClip', {}))
        self.ns = int(sc.get('curveCount', 0))
        self.curves: dict[int, tuple[list[float], list]] = {}
        words = sc.get('data') or []
        raw = struct.pack(f'<{len(words)}I', *words)
        pos = 0
        while pos + 8 <= len(raw):
            t, n = struct.unpack_from('<fI', raw, pos)
            pos += 8
            for _ in range(n):
                idx = struct.unpack_from('<i', raw, pos)[0]
                co = struct.unpack_from('<4f', raw, pos + 4)
                pos += 20
                times, keys = self.curves.setdefault(idx, ([], []))
                times.append(t)
                keys.append(co)
        self.nd = int(dc.get('m_CurveCount', 0))
        self.dense = dc.get('m_SampleArray') or []
        self.dense_frames = int(dc.get('m_FrameCount', 0))
        self.dense_rate = float(dc.get('m_SampleRate', 30.0)) or 30.0
        self.dense_begin = float(dc.get('m_BeginTime', 0.0))
        self.const = clip.get('m_ConstantClip', {}).get('data') or []
        self.start = float(mc.get('m_StartTime', 0.0))
        self.stop = float(mc.get('m_StopTime', 0.0))
        self.loop = bool(mc.get('m_LoopTime', True))

    def value(self, i: int, t: float) -> float:
        if i < self.ns:
            if i not in self.curves:
                return 0.0
            times, keys = self.curves[i]
            k = max(0, bisect.bisect_right(times, t) - 1)
            c = keys[k]
            dt = 0.0 if times[k] < -1e30 else t - times[k]
            return ((c[0] * dt + c[1]) * dt + c[2]) * dt + c[3]
        i -= self.ns
        if i < self.nd:
            if self.dense_frames <= 0:
                return 0.0
            f = (t - self.dense_begin) * self.dense_rate
            f0 = min(max(int(math.floor(f)), 0), self.dense_frames - 1)
            f1 = min(f0 + 1, self.dense_frames - 1)
            a = f - f0 if f1 > f0 else 0.0
            v0, v1 = (self.dense[f0 * self.nd + i], self.dense[f1 * self.nd + i])
            return v0 + (v1 - v0) * min(max(a, 0.0), 1.0)
        i -= self.nd
        return float(self.const[i]) if i < len(self.const) else 0.0

def hermite(keys: list, t: float, comps: str) -> list[float]:
    if not keys:
        return [0.0] * len(comps)
    def get(v, c):
        return float(v.get(c, 0.0)) if isinstance(v, dict) else float(v)
    if t <= keys[0]['time']:
        return [get(keys[0]['value'], c) for c in comps]
    for a, b in zip(keys, keys[1:]):
        if t > b['time']:
            continue
        dt = b['time'] - a['time']
        if dt <= 0:
            return [get(b['value'], c) for c in comps]
        u = (t - a['time']) / dt
        u2, u3 = (u * u, u * u * u)
        out = []
        for c in comps:
            p0, p1 = (get(a['value'], c), get(b['value'], c))
            m0, m1 = (get(a.get('outSlope', 0.0), c), get(b.get('inSlope', 0.0), c))
            if not (math.isfinite(m0) and math.isfinite(m1)):
                out.append(p0)
                continue
            out.append((2 * u3 - 3 * u2 + 1) * p0 + (u3 - 2 * u2 + u) * dt * m0 + (-2 * u3 + 3 * u2) * p1 + (u3 - u2) * dt * m1)
        return out
    return [get(keys[-1]['value'], c) for c in comps]

def reduce_keys(arr, kind: str) -> np.ndarray:
    n = len(arr)
    if n <= 2:
        return np.arange(n)
    if kind in ('active', 'renderer'):
        changed = np.flatnonzero(np.any(arr[1:] != arr[:-1], axis=1)) + 1
        return np.unique(np.concatenate(([0], changed, [n - 1])))
    tol = {'rot': 0.5, 'pos': 0.002, 'scale': 0.002}[kind]
    keep = [0]
    i = 0
    while i < n - 1:
        lo, hi = (i + 1, n - 1)
        step = 2
        best = i + 1
        while True:
            j = min(i + step, hi)
            t = ((np.arange(i + 1, j) - i) / (j - i))[:, None]
            mid = arr[i] + (arr[j] - arr[i]) * t
            if kind == 'rot':
                mid = mid / np.linalg.norm(mid, axis=1, keepdims=True)
                err = 2 * np.degrees(np.arccos(np.clip(np.abs(np.sum(mid * arr[i + 1:j], axis=1)), 0, 1))) if j > i + 1 else np.zeros(1)
            else:
                err = np.linalg.norm(mid - arr[i + 1:j], axis=1) if j > i + 1 else np.zeros(1)
            if err.max() > tol:
                break
            best = j
            if j == hi:
                break
            step *= 2
        lo2, hi2 = (best, min(i + step, hi))
        while hi2 - lo2 > 1:
            j = (lo2 + hi2) // 2
            t = ((np.arange(i + 1, j) - i) / (j - i))[:, None]
            mid = arr[i] + (arr[j] - arr[i]) * t
            if kind == 'rot':
                mid = mid / np.linalg.norm(mid, axis=1, keepdims=True)
                err = 2 * np.degrees(np.arccos(np.clip(np.abs(np.sum(mid * arr[i + 1:j], axis=1)), 0, 1)))
            else:
                err = np.linalg.norm(mid - arr[i + 1:j], axis=1)
            if err.max() > tol:
                hi2 = j
            else:
                lo2 = j
        i = max(lo2, i + 1)
        keep.append(i)
    return np.array(keep)

def compact(values, kind: str) -> tuple[np.ndarray, np.ndarray]:
    a = np.asarray(values, dtype=np.float32)
    if len(a) > 1 and np.allclose(a, a[0], atol=1e-5):
        return (a[:1], np.zeros(1, np.int64))
    if kind == 'rot':
        for i in range(1, len(a)):
            if np.dot(a[i], a[i - 1]) < 0:
                a[i] = -a[i]
    keys = reduce_keys(a, kind)
    return (a[keys], keys)

class Converter:

    def __init__(self, path: Path) -> None:
        self.env = UnityPy.load(str(path))
        self.by_id = {o.path_id: o for o in self.env.objects}
        self.blob = Blob()
        self.meshes: list[dict] = []
        self.mesh_index: dict[int, int] = {}
        self.materials: list[dict] = []
        self.material_index: dict[int, int] = {}
        self.textures: list[dict] = []
        self.texture_index: dict[int, int] = {}
        self.objects: list[dict] = []
        self.object_index: dict[int, int] = {}
        self.warnings: list[str] = []
        self.shaders_seen: set[str] = set()
        self.dot_texture = -1
        self.particle_systems = 0
        self.mirrors = 0
        self.song_events: list = []
        self.animators: list = []
        self.bones: set[int] = set()

    def obj(self, pptr):
        if pptr is None:
            return None
        pid = pptr.get('m_PathID') if isinstance(pptr, dict) else getattr(pptr, 'path_id', None)
        if not pid:
            return None
        return self.by_id.get(pid)

    def script_name(self, mono_tt: dict) -> str | None:
        s = self.obj(mono_tt.get('m_Script'))
        if s is None:
            return None
        st = s.read_typetree()
        return st.get('m_ClassName')

    def texture(self, pptr) -> int:
        o = self.obj(pptr)
        if o is None or o.type.name != 'Texture2D':
            return -1
        if o.path_id in self.texture_index:
            return self.texture_index[o.path_id]
        try:
            tex = o.read()
            entry = {'name': tex.m_Name, 'image': tex.image}
        except Exception as e:
            self.warnings.append(f'texture {o.path_id}: {e}')
            return -1
        self.textures.append(entry)
        self.texture_index[o.path_id] = len(self.textures) - 1
        return self.texture_index[o.path_id]

    def material(self, pptr) -> int:
        o = self.obj(pptr)
        if o is None:
            return -1
        if o.path_id in self.material_index:
            return self.material_index[o.path_id]
        tt = o.read_typetree()
        name = tt.get('m_Name', '')
        shader_name = ''
        sh = self.obj(tt.get('m_Shader'))
        if sh is not None:
            try:
                s = sh.read()
                pf = getattr(s, 'm_ParsedForm', None)
                shader_name = pf.m_Name if pf is not None else getattr(s, 'm_Name', '')
            except Exception:
                shader_name = '?'
        self.shaders_seen.add(shader_name)
        texs, flts, cols = saved_props(tt)
        kind = {'_dark_replace': 'dark', '_glow_replace': 'glow', '_transparent_glow_replace': 'transparent_glow'}.get(name, 'custom')
        main_tex = -1
        for key in ('_MainTex', '_BaseMap', '_Tex', '_Albedo'):
            if key in texs:
                main_tex = self.texture(texs[key].get('m_Texture') if isinstance(texs[key], dict) else None)
                if main_tex >= 0:
                    break
        c = cols.get('_Color') or cols.get('_BaseColor') or cols.get('_TintColor')
        emission = cols.get('_EmissionColor')
        keywords = tt.get('m_ShaderKeywords') or ' '.join(tt.get('m_ValidKeywords') or [])
        entry = {'name': name, 'kind': kind, 'shader': shader_name, 'color': color(c), 'emission': color(emission) if emission is not None and '_EMISSION' in (keywords or '') else None, 'texture': main_tex, 'transparent': bool(tt.get('m_CustomRenderQueue', -1) >= 3000 or flts.get('_Mode', 0) >= 2 or 'Transparent' in shader_name)}
        self.materials.append(entry)
        self.material_index[o.path_id] = len(self.materials) - 1
        return self.material_index[o.path_id]

    def dark_material(self) -> int:
        if 'dark' not in self.material_index:
            self.materials.append({'name': 'mirror', 'kind': 'dark', 'shader': '', 'color': [0.0, 0.0, 0.0, 1.0], 'emission': None, 'texture': -1, 'transparent': False})
            self.material_index['dark'] = len(self.materials) - 1
        return self.material_index['dark']

    def builtin_mesh(self, path_id: int) -> int:
        key = -path_id
        if key in self.mesh_index:
            return self.mesh_index[key]
        gen = BUILTIN_MESHES.get(path_id)
        if gen is None:
            self.warnings.append(f'built-in mesh {path_id} unknown')
            return -1
        name, (verts, normals, uvs, tris) = (gen[0], gen[1]())
        entry = {'name': name, 'v': np.array(verts, np.float32), 'n': np.array(normals, np.float32), 'uv': np.array(uvs, np.float32), 'c': None, 'subs': [np.array(tris, np.int64)]}
        self.meshes.append(entry)
        self.mesh_index[key] = len(self.meshes) - 1
        return self.mesh_index[key]

    def mesh(self, pptr) -> int:
        if isinstance(pptr, dict) and pptr.get('m_FileID', 0) != 0 and pptr.get('m_PathID'):
            return self.builtin_mesh(pptr['m_PathID'])
        o = self.obj(pptr)
        if o is None:
            return -1
        if o.path_id in self.mesh_index:
            return self.mesh_index[o.path_id]
        m = o.read()
        h = MeshHandler(m)
        h.process()
        verts = h.m_Vertices or []
        n = len(verts)
        if n == 0:
            self.warnings.append(f'mesh {m.m_Name}: no vertices')
            return -1
        entry = {'name': m.m_Name, 'v': np.array([v[:3] for v in verts], np.float32), 'n': None, 'uv': None, 'c': None, 'subs': []}
        if h.m_Normals and len(h.m_Normals) == n:
            entry['n'] = np.array([v[:3] for v in h.m_Normals], np.float32)
        if h.m_UV0 and len(h.m_UV0) == n:
            entry['uv'] = np.array([v[:2] for v in h.m_UV0], np.float32)
        if h.m_Colors and len(h.m_Colors) == n:
            entry['c'] = np.array([v[:4] for v in h.m_Colors], np.float32)
        for tri in h.get_triangles():
            entry['subs'].append(np.array([i for t in tri for i in t], np.int64))
        bind = getattr(m, 'm_BindPose', None) or []
        if bind and h.m_BoneWeights and h.m_BoneIndices and len(h.m_BoneWeights) == n and len(h.m_BoneIndices) == n:
            entry['bw'] = np.array([(list(w) + [0.0] * 4)[:4] for w in h.m_BoneWeights], np.float32)
            entry['bi'] = np.array([(list(b) + [0] * 4)[:4] for b in h.m_BoneIndices], np.int32)
            entry['bind'] = np.array([[getattr(bp, f'e{r}{c}') for r in range(4) for c in range(4)] for bp in bind], np.float32)
        self.meshes.append(entry)
        self.mesh_index[o.path_id] = len(self.meshes) - 1
        return self.mesh_index[o.path_id]

    def probuilder_mesh(self, tt: dict, name: str) -> int:
        pos = tt.get('m_Positions') or []
        n = len(pos)
        if n == 0:
            return -1
        groups: dict[int, list[int]] = {}
        for f in tt.get('m_Faces') or []:
            idx = [i for i in f.get('m_Indexes') or [] if 0 <= i < n]
            groups.setdefault(int(f.get('m_SubmeshIndex', 0)), []).extend(idx[:len(idx) // 3 * 3])
        if not any(groups.values()):
            return -1
        uv = tt.get('m_Textures0') or []
        cols = tt.get('m_Colors') or []
        entry = {'name': f'{name} (probuilder)', 'v': np.array([[p['x'], p['y'], p['z']] for p in pos], np.float32), 'n': None, 'uv': np.array([[t['x'], t['y']] for t in uv], np.float32) if len(uv) == n else None, 'c': np.array([[c['r'], c['g'], c['b'], c['a']] for c in cols], np.float32) if len(cols) == n else None, 'subs': [np.array(groups.get(k, []), np.int64) for k in range(max(groups) + 1)]}
        self.meshes.append(entry)
        return len(self.meshes) - 1

    def add_object(self, go_obj, parent: int) -> int:
        if go_obj.path_id in self.object_index:
            return self.object_index[go_obj.path_id]
        go = go_obj.read_typetree()
        idx = len(self.objects)
        self.object_index[go_obj.path_id] = idx
        entry: dict = {'name': go.get('m_Name', ''), 'parent': parent, 'active': bool(go.get('m_IsActive', 1)), 'layer': go.get('m_Layer', 0), '_go': go_obj.path_id}
        self.objects.append(entry)
        transform = None
        comps = []
        for c in go.get('m_Component', []):
            ptr = c.get('component') if isinstance(c, dict) else c
            co = self.obj(ptr)
            if co is not None:
                comps.append(co)
        mono_later = []
        particle_tt = particle_renderer_tt = None
        for co in comps:
            t = co.type.name
            if t in ('Transform', 'RectTransform'):
                transform = co.read_typetree()
            elif t == 'MeshFilter':
                entry['mesh'] = self.mesh(co.read_typetree().get('m_Mesh'))
            elif t == 'MeshRenderer':
                rt = co.read_typetree()
                entry['materials'] = [self.material(p) for p in rt.get('m_Materials', [])]
                entry['rendererEnabled'] = bool(rt.get('m_Enabled', 1))
            elif t == 'SkinnedMeshRenderer':
                rt = co.read_typetree()
                bone_gos = []
                for b in rt.get('m_Bones') or []:
                    bt = self.obj(b)
                    try:
                        bone_gos.append(bt.read_typetree()['m_GameObject']['m_PathID'] if bt is not None else None)
                    except Exception:
                        bone_gos.append(None)
                self.bones.update((g for g in bone_gos if g))
                root = self.obj(rt.get('m_RootBone'))
                try:
                    root_go = root.read_typetree()['m_GameObject']['m_PathID'] if root is not None else None
                except Exception:
                    root_go = None
                entry['mesh'] = self.mesh(rt.get('m_Mesh'))
                entry['materials'] = [self.material(p) for p in rt.get('m_Materials', [])]
                entry['rendererEnabled'] = bool(rt.get('m_Enabled', 1))
                if entry['mesh'] >= 0 and 'bw' in self.meshes[entry['mesh']]:
                    entry['_skin'] = (bone_gos, root_go)
                else:
                    self.warnings.append(f"{entry['name']}: skinned mesh drawn in bind pose")
            elif t == 'MonoBehaviour':
                mono_later.append(co)
            elif t == 'ParticleSystem':
                particle_tt = co.read_typetree()
            elif t == 'ParticleSystemRenderer':
                particle_renderer_tt = co.read_typetree()
            elif t in ('Animator', 'Animation'):
                self.animators.append((idx, t, co))
            elif t in ('Light', 'AudioSource', 'LineRenderer', 'TrailRenderer', 'SpriteRenderer'):
                self.warnings.append(f"{entry['name']}: {t} not supported yet")
        mats = entry.get('materials') or []
        if mats and all((0 <= m < len(self.materials) and any((w in self.materials[m].get('shader', '').lower() for w in ('skybox', 'raymarch'))) for m in mats)):
            entry.pop('mesh', None)
            entry.pop('materials', None)
            self.warnings.append(f"{entry['name']}: pc only sky shader skipped")
        if transform is not None:
            p, r, s = (transform['m_LocalPosition'], transform['m_LocalRotation'], transform['m_LocalScale'])
            entry['pos'] = [p['x'], p['y'], p['z']]
            entry['rot'] = [r['x'], r['y'], r['z'], r['w']]
            entry['scale'] = [s['x'], s['y'], s['z']]
        if particle_tt is not None:
            self.add_particles(entry, particle_tt, particle_renderer_tt)
        for co in mono_later:
            self.add_behaviour(entry, co)
        if transform is not None:
            for child in transform.get('m_Children', []):
                ct = self.obj(child)
                if ct is None:
                    continue
                cgo = self.obj(ct.read_typetree().get('m_GameObject'))
                if cgo is not None:
                    self.add_object(cgo, idx)
        return idx

    def particle_texture(self, renderer_tt: dict | None, uv: dict | None) -> tuple[int, bool, list[float]]:
        tex, additive, tint = (-1, True, [1.0, 1.0, 1.0, 1.0])
        mats = (renderer_tt or {}).get('m_Materials') or []
        mo = self.obj(mats[0]) if mats else None
        if mo is not None:
            mt = mo.read_typetree()
            texs, flts, cols = saved_props(mt)
            for key in ('_MainTex', '_BaseMap', '_TintTexture', '_Tex'):
                if key in texs:
                    tex = self.texture(texs[key].get('m_Texture') if isinstance(texs[key], dict) else None)
                    if tex >= 0:
                        break
            c = cols.get('_TintColor') or cols.get('_Color') or cols.get('_BaseColor')
            if c is not None:
                tint = color(c)
                if '_TintColor' in cols:
                    tint = [min(1.0, v * 2) for v in tint[:3]] + [min(1.0, tint[3] * 2)]
            sh = self.obj(mt.get('m_Shader'))
            name = ''
            if sh is not None:
                try:
                    pf = getattr(sh.read(), 'm_ParsedForm', None)
                    name = pf.m_Name if pf is not None else ''
                except Exception:
                    pass
            self.shaders_seen.add(name)
            low = name.lower()
            additive = 'add' in low or 'glow' in low or not ('alpha' in low or 'blend' in low or 'transparent' in low)
        if tex >= 0 and uv and uv.get('enabled') and uv.get('mode', 0) == 0:
            tx, ty = (max(1, int(uv.get('tilesX', 1))), max(1, int(uv.get('tilesY', 1))))
            if tx > 1 or ty > 1:
                img = self.textures[tex]['image']
                w, h = (img.width // tx, img.height // ty)
                self.textures.append({'name': self.textures[tex]['name'] + ' tile', 'image': img.crop((0, 0, w, h))})
                tex = len(self.textures) - 1
        if tex < 0:
            if self.dot_texture < 0:
                self.textures.append({'name': 'soft dot', 'image': soft_dot()})
                self.dot_texture = len(self.textures) - 1
            tex = self.dot_texture
        return (tex, additive, tint)

    def pick_clip(self, kind: str, tt: dict) -> tuple[dict | None, float]:
        if kind == 'Animation':
            if not tt.get('m_Enabled', 1) or not tt.get('m_PlayAutomatically', 1):
                return (None, 1.0)
            co = self.obj(tt.get('m_Animation'))
            return (co.read_typetree() if co is not None else None, 1.0)
        if not tt.get('m_Enabled', 1):
            return (None, 1.0)
        ctrl = self.obj(tt.get('m_Controller'))
        if ctrl is None:
            return (None, 1.0)
        ct = ctrl.read_typetree()
        if ctrl.type.name == 'AnimatorOverrideController':
            base = self.obj(ct.get('m_Controller'))
            if base is None:
                return (None, 1.0)
            ct = base.read_typetree()
        clips = ct.get('m_AnimationClips') or []
        if not clips:
            return (None, 1.0)
        index, speed = (0, 1.0)
        try:
            sm = ct['m_Controller']['m_StateMachineArray'][0]['data']
            state = sm['m_StateConstantArray'][sm['m_DefaultState']]['data']
            speed = float(state.get('m_Speed', 1.0))
            index = state['m_BlendTreeConstantArray'][0]['data']['m_NodeArray'][0]['data']['m_ClipID']
        except (KeyError, IndexError, TypeError):
            pass
        co = self.obj(clips[index] if 0 <= index < len(clips) else clips[0])
        return (co.read_typetree() if co is not None else None, speed)

    def path_map(self, root: int) -> dict:
        children: dict[int, list[int]] = {}
        for i, o in enumerate(self.objects):
            children.setdefault(o['parent'], []).append(i)
        out = {'': root}
        stack = [(root, '')]
        while stack:
            i, path = stack.pop()
            for c in children.get(i, []):
                p = f"{path}/{self.objects[c]['name']}" if path else self.objects[c]['name']
                out.setdefault(p, c)
                stack.append((c, p))
        return out

    def sample_clip(self, clip: dict, paths: dict) -> tuple[list[dict], float, bool]:
        hashes = {zlib.crc32(p.encode('utf-8')): i for p, i in paths.items()}
        channels: dict[int, dict] = {}
        if clip.get('m_Legacy') and not (clip.get('m_MuscleClip') or {}).get('m_Clip', {}).get('data', {}).get('m_StreamedClip', {}).get('curveCount'):
            curves = []
            for key, kind, comps in (('m_PositionCurves', 'pos', 'xyz'), ('m_RotationCurves', 'rot', 'xyzw'), ('m_EulerCurves', 'euler', 'xyz'), ('m_ScaleCurves', 'scale', 'xyz')):
                for c in clip.get(key) or []:
                    target = paths.get(c.get('path', ''))
                    keys = (c.get('curve') or {}).get('m_Curve') or []
                    if target is not None and keys:
                        curves.append((target, kind, comps, keys))
            for c in clip.get('m_FloatCurves') or []:
                attr = c.get('attribute', '')
                kind = {'m_IsActive': 'active', 'm_Enabled': 'renderer'}.get(attr)
                target = paths.get(c.get('path', ''))
                keys = (c.get('curve') or {}).get('m_Curve') or []
                if kind and target is not None and keys:
                    curves.append((target, kind, 'v', keys))
            length = max((k[-1]['time'] for _, _, _, k in curves), default=0.0)
            loop = clip.get('m_WrapMode', 0) in (0, 2)
            sample = lambda t, curve: hermite(curve[3], t, curve[2])
            todo = [(target, kind, curve) for curve in curves for target, kind in [(curve[0], curve[1])]]
            start = 0.0
        else:
            ms = MuscleSampler(clip)
            start, length, loop = (ms.start, max(0.0, ms.stop - ms.start), ms.loop)
            todo = []
            ci = 0
            for b in (clip.get('m_ClipBindingConstant') or {}).get('genericBindings') or []:
                if b.get('isPPtrCurve'):
                    continue
                tid, attr = (b.get('typeID'), b.get('attribute'))
                dim = TRANSFORM_DIMS.get(attr, 1) if tid == 4 else 1
                target = hashes.get(b.get('path'))
                kind = None
                if tid == 4:
                    kind = {1: 'pos', 2: 'rot', 3: 'scale', 4: 'euler'}.get(attr)
                elif tid == 1 and attr == IS_ACTIVE:
                    kind = 'active'
                elif tid in (23, 137) and attr == ENABLED:
                    kind = 'renderer'
                if kind and target is not None:
                    todo.append((target, kind, list(range(ci, ci + dim))))
                ci += dim
            sample = lambda t, idxs: [ms.value(i, t) for i in idxs]
        length = min(length, MAX_ANIM_SECONDS)
        frames = max(2, int(math.ceil(length * ANIM_FPS)) + 1)
        times = [start + min(length, f / ANIM_FPS) for f in range(frames)]
        for target, kind, ref in todo:
            values = [sample(t, ref) for t in times]
            ch = channels.setdefault(target, {})
            if kind == 'euler':
                kind, values = ('rot', [euler_quat_v(v) for v in values])
            elif kind == 'rot':
                values = [list(np.asarray(v) / max(1e-8, float(np.linalg.norm(v)))) for v in values]
            elif kind in ('active', 'renderer'):
                values = [[1.0 if v[0] > 0.5 else 0.0] for v in values]
            ch[kind] = compact(values, kind)
        tracks = [{'object': target, **ch} for target, ch in channels.items()]
        return (tracks, length, loop)

    def resolve_animations(self) -> list[dict]:
        out = []
        for idx, kind, co in self.animators:
            try:
                clip, speed = self.pick_clip(kind, co.read_typetree())
            except Exception as e:
                self.warnings.append(f"{self.objects[idx]['name']}: animation unreadable ({e})")
                continue
            if clip is None:
                continue
            tracks, length, loop = self.sample_clip(clip, self.path_map(idx))
            if not tracks or length <= 0:
                continue
            out.append({'object': idx, 'clip': clip.get('m_Name', ''), 'length': float(length), 'loop': bool(loop), 'speed': float(speed), 'fps': ANIM_FPS, 'tracks': tracks})
        return out

    def add_particles(self, entry: dict, ps: dict, renderer_tt: dict | None) -> None:
        if renderer_tt is not None and not renderer_tt.get('m_Enabled', 1):
            return
        init = ps.get('InitialModule', {})
        shape = ps.get('ShapeModule', {})
        emission = ps.get('EmissionModule', {})
        radius = shape.get('radius', 1.0)
        arc = shape.get('arc', 360.0)
        out = {
            'duration': float(ps.get('lengthInSec', 5.0)),
            'loop': bool(ps.get('looping', True)),
            'prewarm': bool(ps.get('prewarm', False)),
            'speed': float(ps.get('simulationSpeed', 1.0)),
            'world': ps.get('moveWithTransform', 0) == 1,
            'lifetime': minmax(init.get('startLifetime'), 5.0),
            'startSpeed': minmax(init.get('startSpeed'), 5.0),
            'size': minmax(init.get('startSize'), 1.0),
            'rotation': minmax(init.get('startRotation'), 0.0),
            'color': minmax_color(init.get('startColor')),
            'gravity': sum(minmax(init.get('gravityModifier'), 0.0)) / 2,
            'max': int(init.get('maxNumParticles', 1000)),
            'rate': sum(minmax(emission.get('rateOverTime'), 10.0)) / 2 if emission.get('enabled', True) else 0.0,
            'bursts': [],
            'shape': {
                'type': int(shape.get('type', 4)) if shape.get('enabled', True) else -1,
                'angle': float(shape.get('angle', 25.0)),
                'radius': float(radius.get('value', 1.0) if isinstance(radius, dict) else radius),
                'thickness': float(shape.get('radiusThickness', 1.0)),
                'arc': float(arc.get('value', 360.0) if isinstance(arc, dict) else arc),
                'length': float(shape.get('length', 5.0)),
                'donut': float(shape.get('donutRadius', 0.2)),
                'pos': vec(shape.get('m_Position')),
                'rot': euler_quat(shape.get('m_Rotation')),
                'scale': vec(shape.get('m_Scale'), 1.0),
                'randomDir': float(shape.get('randomDirectionAmount', 0.0)),
                'sphericalDir': float(shape.get('sphericalDirectionAmount', 0.0)),
            },
        }
        if emission.get('enabled', True):
            for b in emission.get('m_Bursts') or []:
                count = b.get('countCurve')
                n = sum(minmax(count, 0.0)) / 2 if count is not None else (b.get('minCount', 0) + b.get('maxCount', 0)) / 2
                out['bursts'].append({'time': float(b.get('time', 0.0)), 'count': float(n), 'cycles': int(b.get('cycleCount', 1)), 'interval': float(b.get('repeatInterval', 0.01)), 'probability': float(b.get('probability', 1.0))})
        vel = ps.get('VelocityModule', {})
        if vel.get('enabled'):
            out['velocity'] = [sum(minmax(vel.get(k), 0.0)) / 2 for k in 'xyz']
            out['velocityWorld'] = bool(vel.get('inWorldSpace', False))
        force = ps.get('ForceModule', {})
        if force.get('enabled'):
            out['gravity'] -= sum(minmax(force.get('y'), 0.0)) / 2 / 9.81
        col = ps.get('ColorModule', {})
        if col.get('enabled'):
            life = color_over_life(col.get('gradient'))
            if life:
                out['colorOverLife'] = life
        size = ps.get('SizeModule', {})
        if size.get('enabled'):
            life = size_over_life(size.get('curve'))
            if life:
                out['sizeOverLife'] = life
        r = renderer_tt or {}
        out['render'] = {'mode': int(r.get('m_RenderMode', 0)), 'lengthScale': float(r.get('m_LengthScale', 2.0)), 'velocityScale': float(r.get('m_VelocityScale', 0.0)), 'cameraVelocityScale': float(r.get('m_CameraVelocityScale', 0.0)), 'maxSize': float(r.get('m_MaxParticleSize', 0.5))}
        out['playOnAwake'] = bool(ps.get('playOnAwake', True))
        out['render']['alignment'] = int(r.get('m_RenderAlignment', 0))
        if out['render']['mode'] == 4:
            mesh = self.mesh(r.get('m_Mesh')) if r.get('m_Mesh') else -1
            if mesh >= 0:
                out['render']['mesh'] = mesh
            else:
                out['render']['mode'] = 0
        out['texture'], out['additive'], out['tint'] = self.particle_texture(renderer_tt, ps.get('UVModule'))
        for module, label in (('NoiseModule', 'noise'), ('CollisionModule', 'collision'), ('SubModule', 'sub emitters'), ('TrailModule', 'trails'), ('LightsModule', 'lights'), ('ExternalForcesModule', 'external forces')):
            if ps.get(module, {}).get('enabled'):
                self.warnings.append(f"{entry['name']}: particle {label} not supported")
        if out['shape']['type'] in (6, 12, 13, 14, 21, 22):
            self.warnings.append(f"{entry['name']}: mesh/sprite particle shape drawn as a box")
        entry['particles'] = out
        self.particle_systems += 1

    def add_behaviour(self, entry: dict, co) -> None:
        try:
            tt = co.read_typetree()
        except Exception as e:
            self.warnings.append(f"{entry['name']}: unreadable script ({e})")
            return
        name = self.script_name(tt)
        if name == 'CustomPlatform':
            self.info = {'name': tt.get('platName', ''), 'author': tt.get('platAuthor', ''), 'hide': {k: bool(v) for k, v in tt.items() if k.startswith('hide')}}
        elif name == 'TubeLight':
            entry['tube'] = {'width': tt.get('width', 0.5), 'length': tt.get('length', 1.0), 'center': tt.get('center', 0.5), 'color': color(tt.get('color')), 'lightsID': int(tt.get('lightsID', 0)), 'alpha': tt.get('colorAlphaMultiplier', 1.0)}
        elif name == 'TrackRings':
            prefab = self.obj(tt.get('trackLaneRingPrefab'))
            entry['rings'] = {'prefabGo': prefab.path_id if prefab is not None else None, 'count': int(tt.get('ringCount', 10)), 'step': tt.get('ringPositionStep', 2.0), 'rotation': bool(tt.get('useRotationEffect', 0)), 'rotationEvent': int(tt.get('rotationSongEventType', 8)), 'rotationStep': tt.get('rotationStep', 5.0), 'flexy': tt.get('rotationFlexySpeed', 1.0), 'startAngle': tt.get('startupRotationAngle', 0.0), 'startStep': tt.get('startupRotationStep', 10.0)}
        elif name == 'TrackMirror':
            entry['materials'] = [self.dark_material()] * max(1, len(entry.get('materials') or []))
            entry['mirror'] = {'tint': color(tt.get('tintColor'))}
            self.mirrors += 1
        elif name in ('TextMeshPro', 'TextMeshProUGUI'):
            entry.pop('mesh', None)
            entry.pop('materials', None)
            self.warnings.append(f"{entry['name']}: text skipped")
        elif name == 'SongEventHandler':
            self.song_events.append(tt)
        elif name == 'ProBuilderMesh':
            if entry.get('mesh', -1) < 0:
                entry['mesh'] = self.probuilder_mesh(tt, entry['name'])
        elif name in ('ProBuilderShape', 'PolyShape'):
            pass
        elif name is not None:
            self.warnings.append(f"{entry['name']}: {name} not supported yet")

    def convert(self) -> tuple[dict, bytes]:
        self.info = {'name': '', 'author': '', 'hide': {}}
        root = None
        for o in self.env.objects:
            if o.type.name != 'MonoBehaviour':
                continue
            try:
                tt = o.read_typetree()
            except Exception:
                continue
            if self.script_name(tt) == 'CustomPlatform':
                root = self.obj(tt.get('m_GameObject'))
                break
        if root is None:
            raise SystemExit('no CustomPlatform component found: is this a platform?')
        self.add_object(root, -1)
        for e in list(self.objects):
            r = e.get('rings')
            if r and r.get('prefabGo') is not None:
                go = self.by_id.get(r['prefabGo'])
                idx = self.add_object(go, -1) if go is not None else -1
                r['prefab'] = idx
                del r['prefabGo']
                if idx >= 0 and self.objects[idx]['parent'] == -1:
                    self.objects[idx]['template'] = True
        doc = {'format': FORMAT_VERSION, **self.info, 'meshes': self.meshes, 'materials': self.materials, 'textures': self.textures, 'objects': self.objects}
        events = self.resolve_events()
        if events:
            doc['events'] = events
        animations = self.resolve_animations()
        if animations:
            doc['animations'] = animations
        for o in self.objects:
            skin = o.pop('_skin', None)
            if skin is None:
                continue
            bone_gos, root_go = skin
            o['skin'] = {'bones': [self.object_index.get(g, -1) if g else -1 for g in bone_gos], 'root': self.object_index.get(root_go, -1) if root_go else -1}
        doc['warnings'] = sorted(set(self.warnings))
        return doc

    def target_index(self, pptr) -> tuple[int, str]:
        o = self.obj(pptr)
        if o is None:
            return (-1, '')
        if o.type.name == 'GameObject':
            return (self.object_index.get(o.path_id, -1), 'GameObject')
        try:
            go = self.obj(o.read_typetree().get('m_GameObject'))
        except Exception:
            return (-1, o.type.name)
        return (self.object_index.get(go.path_id, -1) if go is not None else -1, o.type.name)

    def resolve_events(self) -> list[dict]:
        supported = {('GameObject', 'SetActive'), ('ParticleSystem', 'Play'), ('ParticleSystem', 'Stop'), ('ParticleSystem', 'Clear'), ('ParticleSystem', 'Emit'), ('MeshRenderer', 'set_enabled')}
        out = []
        for tt in self.song_events:
            calls = []
            for c in ((tt.get('OnTrigger') or {}).get('m_PersistentCalls') or {}).get('m_Calls') or []:
                if c.get('m_CallState', 2) == 0:
                    continue
                idx, kind = self.target_index(c.get('m_Target'))
                method = c.get('m_MethodName', '')
                if idx < 0:
                    continue
                if (kind, method) not in supported:
                    self.warnings.append(f'song event {kind}.{method} not supported')
                    continue
                a = c.get('m_Arguments') or {}
                arg = {6: bool(a.get('m_BoolArgument', 0)), 3: int(a.get('m_IntArgument', 0)), 4: float(a.get('m_FloatArgument', 0.0))}.get(c.get('m_Mode', 1))
                calls.append({'object': idx, 'method': method, 'arg': arg})
            if calls:
                out.append({'type': int(tt.get('eventType', 0)), 'value': int(tt.get('value', 0)), 'any': bool(tt.get('anyValue', 0)), 'calls': calls})
        return out

def quat_matrix(q):
    x, y, z, w = q
    return np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)], [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)], [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]], np.float64)

def local_matrix(o):
    m = np.eye(4)
    if 'pos' in o:
        m[:3, :3] = quat_matrix(o['rot']) @ np.diag(o['scale'])
        m[:3, 3] = o['pos']
    return m

def mesh_tris(m) -> int:
    return sum((len(sub) for sub in m['subs'])) // 3

def stats(doc) -> dict:
    objs = doc['objects']
    mult = [1] * len(objs)
    skip = [False] * len(objs)
    for i, o in enumerate(objs):
        r = o.get('rings')
        if r and r.get('prefab', -1) >= 0:
            p = r['prefab']
            for j in subtree(objs, p):
                mult[j] = r['count']
    for i, o in enumerate(objs):
        if o.get('template') and mult[i] == 1:
            for j in subtree(objs, i):
                skip[j] = True
    tris = calls = 0
    for i, o in enumerate(objs):
        if skip[i] or o.get('mesh', -1) < 0:
            continue
        m = doc['meshes'][o['mesh']]
        tris += mesh_tris(m) * mult[i]
        calls += max(1, len(m['subs'])) * mult[i]
    return {'triangles': tris, 'drawCalls': calls}

def subtree(objs, root) -> list[int]:
    children = {}
    for i, o in enumerate(objs):
        children.setdefault(o['parent'], []).append(i)
    stack = [root]
    out = []
    while stack:
        k = stack.pop()
        out.append(k)
        stack += children.get(k, [])
    return out

def merge_static(doc) -> int:
    objs, meshes = (doc['objects'], doc['meshes'])
    n = len(objs)
    world = [None] * n
    for i, o in enumerate(objs):
        p = o['parent']
        world[i] = (world[p] if p >= 0 else np.eye(4)) @ local_matrix(o)
    dynamic = set()
    for ev in doc.get('events', []):
        for c in ev['calls']:
            dynamic.update(subtree(objs, c['object']))
    for anim in doc.get('animations', []):
        for tr in anim['tracks']:
            dynamic.update(subtree(objs, tr['object']))
    for i, o in enumerate(objs):
        if 'skin' in o:
            dynamic.add(i)
            for b in o['skin']['bones'] + [o['skin']['root']]:
                if b >= 0:
                    dynamic.update(subtree(objs, b))
    for i, o in enumerate(objs):
        if o.get('tube') or o.get('rings') or o.get('template') or o.get('mirror') or (not o.get('active', True)):
            dynamic.update(subtree(objs, i))
        r = o.get('rings')
        if r and r.get('prefab', -1) >= 0:
            dynamic.update(subtree(objs, r['prefab']))
    groups: dict[int, list] = {}
    merged_objects = 0
    uses: dict[int, int] = {}
    for i, o in enumerate(objs):
        if i not in dynamic and o.get('mesh', -1) >= 0:
            uses[o['mesh']] = uses.get(o['mesh'], 0) + 1
    for i, o in enumerate(objs):
        if i in dynamic or o.get('mesh', -1) < 0 or (not o.get('rendererEnabled', True)):
            continue
        m = meshes[o['mesh']]
        if uses[o['mesh']] > 1 and len(m['v']) > 4000:
            continue
        mats = o.get('materials') or []
        if not mats:
            continue
        w = world[i]
        nm = np.linalg.pinv(w[:3, :3]).T
        v = m['v'].astype(np.float64) @ w[:3, :3].T + w[:3, 3]
        nrm = None
        if m['n'] is not None:
            nrm = m['n'].astype(np.float64) @ nm.T
            nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-09)
        flip = np.linalg.det(w[:3, :3]) < 0
        for k, sub in enumerate(m['subs']):
            mat = mats[min(k, len(mats) - 1)]
            idx = sub.reshape(-1, 3)
            if flip:
                idx = idx[:, ::-1]
            groups.setdefault(mat, []).append((v, nrm, m['uv'], m['c'], idx))
        del o['mesh']
        o.pop('materials', None)
        merged_objects += 1
    for mat, parts in groups.items():
        chunk, count = ([], 0)

        def flush():
            if not chunk:
                return
            vs, ns, uvs, cs, tri = ([], [], [], [], [])
            base = 0
            want_n = all((p[1] is not None for p in chunk))
            want_uv = any((p[2] is not None for p in chunk))
            want_c = any((p[3] is not None for p in chunk))
            for v, nrm, uv, c, idx in chunk:
                used = np.unique(idx)
                remap = np.full(len(v), -1, np.int64)
                remap[used] = np.arange(len(used)) + base
                vs.append(v[used])
                tri.append(remap[idx].reshape(-1))
                if want_n:
                    ns.append(nrm[used])
                if want_uv:
                    uvs.append(uv[used] if uv is not None else np.zeros((len(used), 2)))
                if want_c:
                    cs.append(c[used] if c is not None else np.ones((len(used), 4)))
                base += len(used)
            meshes.append({'name': f'Merged {mat}', 'v': np.concatenate(vs).astype(np.float32), 'n': np.concatenate(ns).astype(np.float32) if want_n else None, 'uv': np.concatenate(uvs).astype(np.float32) if want_uv else None, 'c': np.concatenate(cs).astype(np.float32) if want_c else None, 'subs': [np.concatenate(tri)]})
            objs.append({'name': f'Merged {mat}', 'parent': -1, 'active': True, 'layer': 0, 'mesh': len(meshes) - 1, 'materials': [mat]})
            chunk.clear()
        for part in parts:
            chunk.append(part)
            count += len(part[0])
            if count > 500000:
                flush()
                count = 0
        flush()
    return merged_objects

def prune_meshes(doc) -> None:
    rendered = [o['particles']['render'] for o in doc['objects'] if 'mesh' in o.get('particles', {}).get('render', {})]
    used = sorted({o['mesh'] for o in doc['objects'] if o.get('mesh', -1) >= 0} | {r['mesh'] for r in rendered})
    remap = {old: new for new, old in enumerate(used)}
    doc['meshes'] = [doc['meshes'][i] for i in used]
    for o in doc['objects']:
        if o.get('mesh', -1) >= 0:
            o['mesh'] = remap[o['mesh']]
    for r in rendered:
        r['mesh'] = remap[r['mesh']]

def prune_materials(doc) -> None:
    used = sorted({m for o in doc['objects'] for m in o.get('materials') or [] if m >= 0})
    remap = {old: new for new, old in enumerate(used)}
    doc['materials'] = [doc['materials'][i] for i in used]
    for o in doc['objects']:
        if o.get('materials'):
            o['materials'] = [remap.get(m, -1) for m in o['materials']]
    particles = [o['particles'] for o in doc['objects'] if 'particles' in o]
    tex = sorted({m['texture'] for m in doc['materials'] if m['texture'] >= 0} | {p['texture'] for p in particles if p['texture'] >= 0})
    tremap = {old: new for new, old in enumerate(tex)}
    doc['textures'] = [doc['textures'][i] for i in tex]
    for m in doc['materials']:
        m['texture'] = tremap.get(m['texture'], -1)
    for p in particles:
        p['texture'] = tremap.get(p['texture'], -1)

def decimate_mesh(m, ratio: float) -> None:
    import pyfqmr
    from scipy.spatial import cKDTree
    new_v, new_n, new_uv, new_c, new_subs = ([], [], [], [], [])
    base = 0
    tree = cKDTree(m['v'])
    for sub in m['subs']:
        idx = sub.reshape(-1, 3)
        used = np.unique(idx)
        local = np.full(len(m['v']), -1, np.int64)
        local[used] = np.arange(len(used))
        sv, sf = (m['v'][used].astype(np.float64), local[idx])
        target = max(4, int(len(sf) * ratio))
        if len(sf) > 64 and target < len(sf):
            s = pyfqmr.Simplify()
            s.setMesh(sv, sf.astype(np.int32))
            s.simplify_mesh(target_count=target, aggressiveness=7, preserve_border=False, verbose=False)
            dv, df, _ = s.getMesh()
        else:
            dv, df = (sv, sf)
        _, near = tree.query(dv)
        new_v.append(dv.astype(np.float32))
        if m['n'] is not None:
            new_n.append(m['n'][near])
        if m['uv'] is not None:
            new_uv.append(m['uv'][near])
        if m['c'] is not None:
            new_c.append(m['c'][near])
        new_subs.append(np.asarray(df, np.int64).reshape(-1) + base)
        base += len(dv)
    m['v'] = np.concatenate(new_v)
    m['n'] = np.concatenate(new_n) if new_n else None
    m['uv'] = np.concatenate(new_uv) if new_uv else None
    m['c'] = np.concatenate(new_c) if new_c else None
    m['subs'] = new_subs

def decimate_to_budget(doc, budget: int) -> None:
    for _ in range(3):
        total = stats(doc)['triangles']
        if total <= budget:
            return
        ratio = budget / total * 0.97
        for m in doc['meshes']:
            if mesh_tris(m) > 64 and 'bw' not in m:
                decimate_mesh(m, ratio)

def serialize(doc, max_texture: int) -> tuple[dict, bytes]:
    blob = Blob()
    out = dict(doc)
    meshes = []
    for m in doc['meshes']:
        e = {'name': m['name'], 'vertexCount': int(len(m['v'])), 'vertices': blob.add(np.ascontiguousarray(m['v'], '<f4').tobytes())}
        if m['n'] is not None:
            e['normals'] = blob.add(np.ascontiguousarray(m['n'], '<f4').tobytes())
        if m['uv'] is not None:
            e['uv0'] = blob.add(np.ascontiguousarray(m['uv'], '<f4').tobytes())
        if m['c'] is not None:
            e['colors'] = blob.add(np.ascontiguousarray(m['c'], '<f4').tobytes())
        e['submeshes'] = [blob.add(np.ascontiguousarray(s, '<u4').tobytes()) + [int(len(s))] for s in m['subs']]
        if 'bw' in m:
            e['boneWeights'] = blob.add(np.ascontiguousarray(m['bw'], '<f4').tobytes())
            e['boneIndices'] = blob.add(np.ascontiguousarray(m['bi'], '<i4').tobytes())
            e['bindposes'] = blob.add(np.ascontiguousarray(m['bind'], '<f4').tobytes())
        meshes.append(e)
    out['meshes'] = meshes
    textures = []
    for t in doc['textures']:
        img = t['image']
        if max(img.size) > max_texture:
            k = max_texture / max(img.size)
            img = img.resize((max(1, int(img.width * k)), max(1, int(img.height * k))))
        buf = io.BytesIO()
        img.save(buf, format='PNG', optimize=True)
        textures.append({'name': t['name'], 'png': blob.add(buf.getvalue()), 'w': img.width, 'h': img.height})
    out['textures'] = textures
    anims = []
    for a in doc.get('animations', []):
        tracks = []
        for tr in a['tracks']:
            e = {'object': tr['object']}
            for k in ('pos', 'rot', 'scale', 'active', 'renderer'):
                if k not in tr:
                    continue
                values, keys = tr[k]
                if k == 'rot':
                    data = np.ascontiguousarray(np.round(np.clip(values, -1, 1) * 32767), '<i2')
                else:
                    data = np.ascontiguousarray(values, '<f4')
                e[k] = blob.add(data.tobytes()) + [int(len(values))]
                e[k + 'Keys'] = blob.add(np.ascontiguousarray(keys, '<u2').tobytes()) + [int(len(keys))]
            tracks.append(e)
        anims.append({**a, 'tracks': tracks})
    if anims:
        out['animations'] = anims
    out['objects'] = [{k: v for k, v in o.items() if k != '_go'} for o in doc['objects']]
    return (out, bytes(blob.buf))

def write_qplat(path: Path, doc: dict, blob: bytes) -> None:
    js = json.dumps(doc, separators=(',', ':')).encode('utf-8')
    with open(path, 'wb') as f:
        f.write(b'QPLT')
        f.write(struct.pack('<II', FORMAT_VERSION, len(js)))
        f.write(js)
        f.write(blob)

def main() -> None:
    import argparse
    ap = argparse.ArgumentParser(description='Convert a PC custom platform (.plat) into a Void .qplat.')
    ap.add_argument('input')
    ap.add_argument('output', nargs='?')
    ap.add_argument('--budget', type=int, default=TRIANGLE_BUDGET, help=f'triangle budget; bigger platforms are simplified (default {TRIANGLE_BUDGET})')
    ap.add_argument('--max-texture', type=int, default=512, help='largest texture side in pixels (default 512)')
    ap.add_argument('--no-merge', action='store_true', help='keep every object separate')
    ap.add_argument('--no-decimate', action='store_true', help='never simplify meshes')
    args = ap.parse_args()
    src = Path(args.input)
    dst = Path(args.output) if args.output else src.with_suffix('.qplat')
    conv = Converter(src)
    doc = conv.convert()
    before = stats(doc)
    merged = 0 if args.no_merge else merge_static(doc)
    prune_meshes(doc)
    prune_materials(doc)
    if not args.no_decimate:
        decimate_to_budget(doc, args.budget)
    after = stats(doc)
    doc['stats'] = after
    out, blob = serialize(doc, args.max_texture)
    write_qplat(dst, out, blob)
    print(f"{out['name']!r} by {out['author']!r} -> {dst.name} ({dst.stat().st_size // 1024} KB)")
    print(f"  triangles {before['triangles']:,} -> {after['triangles']:,}   draw calls {before['drawCalls']:,} -> {after['drawCalls']:,}   ({merged} objects merged)")
    print(f"  {len(out['materials'])} materials, {len(out['textures'])} textures (max {args.max_texture}px), {sum((1 for o in out['objects'] if 'tube' in o))} tube lights, {sum((1 for o in out['objects'] if 'rings' in o))} ring sets")
    if conv.particle_systems or conv.mirrors:
        print(f'  {conv.particle_systems} particle systems, {conv.mirrors} mirrors')
    print('  shaders:', ', '.join(sorted(conv.shaders_seen)) or '-')
    if after['triangles'] > args.budget:
        print(f"  WARNING: still {after['triangles']:,} triangles, over the {args.budget:,} budget")
    for w in out['warnings'][:10]:
        print('  note:', w)
if __name__ == '__main__':
    main()
