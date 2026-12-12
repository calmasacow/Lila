"""Rewrites Maya tools as Lila scripts, one way, for studios that have left Maya.

A call changes only when its Lila equivalent gives the same result. The rest stay on maya.cmds, which keeps working in Lila,
marked "# TODO(lila)" and listed in the report with the reason. Comments and layout are kept.

    from maya import translate
    text, report = translate.source(open("tool.py").read())
    translate.folder("X:/tools", "X:/tools_lila")

The equivalents are in maya._equivalents and join the command table's own flags. maya._translate is the machinery.
"""

import ast
import collections
import importlib
import os
import shutil
import warnings

APIS = {"cmds": "maya.cmds", "pymel": "pymel", "OpenMaya": "OpenMaya", "PySide2": "PySide2 imports", "mel": "maya.mel", "utils": "maya.utils"}


def _load():
    """The equivalents, put in the table the first time anything is translated."""
    from maya import cmds  # noqa: F401  (fills the table)
    from maya import _registry

    if not _registry.EQUIVALENTS:
        for module in ("scene", "system", "left"):
            importlib.import_module(f"maya._equivalents.{module}")


def _empty(error=None):
    return {"converted": 0, "kept": 0, "todo": [], "error": error, "apis": {}, "commands": {}, "left": [], "values": []}


def source(text, foreign=frozenset()):
    """(translated text, report) of one Python file. foreign: the attributes the tool's other files set on objects.

    The report's keys:
      converted, kept  how many maya.cmds calls changed, and how many stayed
      todo             the ones that stayed, as (line, command)
      left             every Maya call that stayed, as (line, api, name, reason)
      apis             {api: [converted, left]}
      commands         {api: {command: how many changed}}
      values           commands passed around without being called
      error            why the file wasn't read, or None
    """
    _load()
    from maya._translate.rewrite import Rewriter

    mark = "\ufeff" if text.startswith("\ufeff") else ""
    text = text[len(mark) :]
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", SyntaxWarning)
        try:
            tree = ast.parse(text)
        except SyntaxError as e:
            return mark + text, _empty(f"not Python 3: {e.msg} (line {e.lineno})")
    r = Rewriter(text, tree, foreign)
    r.run()
    out = r.result()
    left = collections.Counter(api for _, api, _, _ in r.left)
    return mark + out, {
        "converted": r.converted["cmds"],
        "kept": left["cmds"],
        "todo": sorted((line, name) for line, api, name, _ in r.left if api == "cmds"),
        "error": None,
        "apis": {api: [r.converted[api], left[api]] for api in {*r.converted, *left}},
        "commands": {api: {name: n for (a, name), n in r.changed.items() if a == api} for api, _ in r.changed},
        "left": sorted(r.left),
        "values": sorted(r.values),
    }


def _read(path):
    """A Python file's text by the encoding it declares, and that encoding. None when it can't be read."""
    import tokenize

    try:
        with open(path, "rb") as f:
            encoding = tokenize.detect_encoding(f.readline)[0]
        with open(path, encoding=encoding, newline="") as f:
            return f.read(), encoding
    except (UnicodeDecodeError, SyntaxError, LookupError):
        return None, None


def _fields(path):
    """{file: the attribute names it sets on objects} for every Python file under a folder."""
    from maya._translate.facts import stored_fields

    out = {}
    for base, _, files in os.walk(path):
        for f in files:
            text = _read(os.path.join(base, f))[0] if f.endswith(".py") else None
            if text is not None:
                try:
                    with warnings.catch_warnings():
                        warnings.simplefilter("ignore", SyntaxWarning)
                        out[os.path.join(base, f)] = frozenset(stored_fields(ast.parse(text.lstrip("\ufeff"))))
                except SyntaxError:
                    out[os.path.join(base, f)] = frozenset("*")
    return out


def folder(path, out, trace=None):
    """Translates every .py under a folder into another, copying everything else. Returns {file: report}.

    trace: a recording of the tool running (maya._translate.trace), to say in the report what its dynamic calls came to.
    """
    from maya._translate import trace as recorded

    seen = recorded.load(trace) if isinstance(trace, str) else trace or {}
    path, out = os.path.abspath(path), os.path.abspath(out)
    a, b = os.path.normcase(path), os.path.normcase(out)
    if os.path.splitdrive(a)[0] == os.path.splitdrive(b)[0] and os.path.commonpath([a, b]) in (a, b):
        raise ValueError("the source and output folders can't be inside one another")
    reports, fields = {}, _fields(path)
    for base, dirs, files in os.walk(path):
        dirs[:] = [d for d in dirs if d not in ("__pycache__", ".git")]
        for f in files:
            full = os.path.join(base, f)
            rel = os.path.relpath(full, path)
            target = os.path.join(out, rel)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            if f.endswith(".mel"):
                reports[rel] = _empty("MEL is not translated. It runs as it is")
            if not f.endswith(".py"):
                shutil.copyfile(full, target)
                continue
            text, encoding = _read(full)
            if text is None:
                reports[rel] = _empty("its encoding can't be read")
                shutil.copyfile(full, target)
                continue
            text, reports[rel] = source(text, frozenset().union(*(names for f, names in fields.items() if f != full)))
            reports[rel]["left"] = recorded.explain(reports[rel]["left"], seen.get(os.path.normcase(full), {}))
            with open(target, "w", encoding=encoding, newline="") as made:
                made.write(text)
    return reports


def totals(reports):
    """{api: [converted, left]} over many reports."""
    out = {}
    for r in reports.values():
        for api, (done, left) in r["apis"].items():
            row = out.setdefault(api, [0, 0])
            row[0] += done
            row[1] += left
    return out


def summary(reports):
    """The report as text: what converted in each file, what is left and why."""
    out = []
    for name, r in sorted(reports.items()):
        if r["error"]:
            out.append(f"{name}: {r['error']}")
            continue
        counts = ", ".join(f"{APIS.get(api, api)} {done} converted {left} left" for api, (done, left) in sorted(r["apis"].items()))
        out.append(f"{name}: {counts or 'no Maya calls'}")
        out += [f"    line {line}: {_shown(api, command)}: {why}" for line, api, command, why in r["left"]]
        out += [f"    line {line}: {_shown('cmds', command)} is passed around without being called" for line, _, command in r["values"]]
    out.append(f"\n{len(reports)} files")
    out += [f"{APIS.get(api, api)}: {done} converted, {left} left" for api, (done, left) in sorted(totals(reports).items())]
    return "\n".join(out)


def _shown(api, name):
    return f"maya.cmds.{name}" if api == "cmds" else f"{api}.{name}" if api in ("pymel", "OpenMaya") else name


def for_editor(text, filename):
    """What the Script Editor's Translate Maya Script shows: {"text", "changed", "report"}. The report's lines link to the tab."""
    made, report = source(text)
    if report["error"]:
        return {"text": text, "changed": False, "report": f"Not translated: {report['error']}"}
    if not report["apis"]:
        return {"text": text, "changed": False, "report": "No Maya calls to translate"}
    done, left = (sum(row[i] for row in report["apis"].values()) for i in (0, 1))
    out = [f"Translated {done} Maya call{'s' * (done != 1)}, {left} left on Maya's modules"]
    out += [f'  File "{filename}", line {line}: {_shown(api, command)}: {why}' for line, api, command, why in report["left"]]
    return {"text": made, "changed": made != text, "report": "\n".join(out)}


def main(argv):
    if len(argv) != 2:
        print("usage: lilabatch --translate-maya <folder> <output folder>")
        return 2
    reports = folder(*argv)
    text = summary(reports)
    with open(os.path.join(argv[1], "lila_translation.txt"), "w", encoding="utf-8") as f:
        f.write(text + "\n")
    print(text)
    return 0
