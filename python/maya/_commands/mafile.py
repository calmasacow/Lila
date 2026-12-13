"""Maya ASCII files of animation curves alone, as animation libraries save them. Lila's Maya importer reads them back."""

import json
import math

import _lila

import maya
from maya import cmds
from maya._commands.scene import lila

# Maya's tangent numbers, as Lila's Maya importer reads them.
TANGENTS = {"fixed": 1, "linear": 2, "flat": 3, "step": 5, "spline": 9, "clamped": 10, "auto": 18}
INFINITIES = {"constant": 0, "linear": 1, "cycle": 3, "cycleRelative": 4, "oscillate": 5}
TIME_UNITS = {15.0: "game", 24.0: "film", 25.0: "pal", 30.0: "ntsc", 48.0: "show", 50.0: "palf", 60.0: "ntscf"}
CURVES = ("animCurveTL", "animCurveTA", "animCurveTU")


def write_curves(path, nodes):
    """Writes the animation curves named to a .ma file. Raises for anything else among them, and for what the file can't hold."""
    from maya._commands.anim import fps

    kinds = {n: cmds.nodeType(n) for n in nodes}
    other = sorted(n for n, k in kinds.items() if k not in CURVES)
    if other:
        raise maya.unsupported(f"cmds.file: exporting {other[0]} ({kinds[other[0]]}) to a .ma file; Lila writes animation curves alone")
    rate = fps()
    unit = TIME_UNITS.get(rate, f"{rate:g}fps")
    lines = ["//Maya ASCII scene", f"//Name: {path.replace(chr(92), '/').split('/')[-1]}", "//Codeset: UTF-8",
             f"currentUnit -l centimeter -a degree -t {unit};"]
    for node in nodes:
        lines += _curve(node, kinds[node], rate)
    lines += ["select -ne :time1;", "// End of file", ""]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))


def _curve(node, kind, rate):
    if lila("getAttr", node + ".weightedTangents"):
        raise maya.unsupported(f"cmds.file: writing {node}'s weighted tangents to a .ma file")
    keys = json.loads(lila("getAttr", node + ".keys") or "[]")
    # A rotation curve's tangent heights are in radians where its values are in degrees.
    height = math.pi / 180.0 if kind == "animCurveTA" else 1.0
    out = [f'createNode {kind} -n "{node}";', '\tsetAttr ".tan" 18;', '\tsetAttr ".wgt" no;']
    if keys:
        last = len(keys) - 1
        pairs = " ".join(f"{_num(k['t'] * rate)} {_num(k['v'])}" for k in keys)
        out.append(f'\tsetAttr -s {len(keys)} ".ktv[0:{last}]"  {pairs};')
        for side, attr, angle in (("i", "kit", "ia"), ("o", "kot", "oa")):
            types = [TANGENTS[k.get(side, "auto")] for k in keys]
            if any(t != 18 for t in types):
                out.append(f'\tsetAttr -s {len(keys)} ".{attr}[0:{last}]"  {" ".join(map(str, types))};')
            fixed = [(i, math.radians(k.get(angle, 0.0))) for i, k in enumerate(keys) if k.get(side, "auto") == "fixed"]
            for i, a in fixed:
                out.append(f'\tsetAttr ".k{side}x[{i}]" {_num(math.cos(a))};')
                out.append(f'\tsetAttr ".k{side}y[{i}]" {_num(math.sin(a) * height)};')
    for attr, short in (("preInfinity", "pre"), ("postInfinity", "pst")):
        value = cmds.getAttr(f"{node}.{attr}")
        if value:
            out.append(f'\tsetAttr ".{short}" {value};')
    if cmds.getAttr(node + ".useCurveColor"):
        r, g, b = cmds.getAttr(node + ".curveColor")[0]
        out += ['\tsetAttr ".ucc" yes;', f'\tsetAttr ".cc" -type "float3" {_num(r)} {_num(g)} {_num(b)};']
    return out


def _num(v):
    """The shortest text that reads back as the same number."""
    text = repr(float(v))
    return text[:-2] if text.endswith(".0") else text
