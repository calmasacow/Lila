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
import contextlib
import importlib
import os
import re
import shutil
import sys
import warnings

APIS = {"procs": "MEL procs", "cmds from MEL": "maya.cmds calls from MEL", "cmds": "maya.cmds", "pymel": "pymel", "OpenMaya": "OpenMaya", "PySide2": "PySide2 imports", "mel": "maya.mel", "utils": "maya.utils"}


_WORDS = re.compile(r"\w+")


def _module_name(path):
    stem = os.path.splitext(os.path.basename(path))[0]
    return os.path.basename(os.path.dirname(path)) if stem == "__init__" else stem


def _load():
    """The equivalents, put in the table the first time anything is translated."""
    from maya import cmds  # noqa: F401  (fills the table)
    from maya import _registry

    if not _registry.EQUIVALENTS:
        for module in ("scene", "system", "left"):
            importlib.import_module(f"maya._equivalents.{module}")


def _empty(error=None):
    return {"converted": 0, "kept": 0, "todo": [], "error": error, "apis": {}, "commands": {}, "left": [], "values": [], "suggested": []}


@contextlib.contextmanager
def _deep():
    """Room for a long elif chain or a string added up over hundreds of lines, each step of which is one level deeper."""
    before = sys.getrecursionlimit()
    sys.setrecursionlimit(max(before, 30000))
    try:
        yield
    finally:
        sys.setrecursionlimit(before)


def source(text, foreign=None, module=""):
    """(translated text, report) of one Python file. foreign: what the tool's other files do with it (facts.Foreign), by its module name.

    The report's keys:
      converted, kept  how many maya.cmds calls changed, and how many stayed
      todo             the ones that stayed, as (line, command)
      left             every Maya call that stayed, as (line, api, name, reason)
      apis             {api: [converted, left]}
      commands         {api: {command: how many changed}}
      values           commands passed around without being called
      suggested        calls left whose mark suggests a Lila call to check, as (line, the call, what to check)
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
    try:
        with _deep():
            r = Rewriter(text, tree, foreign, module)
            r.run()
            out = r.result()
    except RecursionError:
        return mark + text, _empty("it is nested too deeply")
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
        "suggested": sorted(r.suggested),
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


def mel_source(text, name=""):
    """(Python, report) of a MEL script: its procs as functions, and what they call as source() has it.

    The report is source()'s, with the procs under "procs" in "apis" and "left", and the calls under "cmds from MEL". What can't be
    written in Python exactly stays in MEL, and the MEL file still has to be there for it.
    """
    _load()
    from maya._translate import mel

    try:
        with _deep():
            python, told = mel.python_of(text, name)
    except RecursionError:
        return "", _empty("it is nested too deeply")
    if told["error"]:
        return "", _empty(told["error"])
    report = _empty()
    if python:
        python, report = source(python)
        if "cmds" in report["apis"]:
            report["apis"]["cmds from MEL"] = report["apis"].pop("cmds")
        if "cmds" in report["commands"]:
            report["commands"]["cmds from MEL"] = report["commands"].pop("cmds")
        report["left"] = [(line, "cmds from MEL" if api == "cmds" else api, command, why) for line, api, command, why in report["left"]]
    report["apis"]["procs"] = [len(told["procs"]), len({proc for _, proc, _ in told["left"] if proc})]
    report["left"] = [(line, "procs", proc or "the script itself", why) for line, proc, why in told["left"]] + report["left"]
    return python, report


def _mel_file(full, target, beside):
    """Writes a .mel file's Python beside its copy, as tool.py or tool_mel.py when there is a tool.py. The .mel keeps its own callers."""
    try:
        with open(full, encoding="utf-8", newline="") as f:
            text = f.read()
    except UnicodeDecodeError:
        return _empty("its encoding can't be read")
    python, report = mel_source(text, os.path.basename(full))
    if python:
        stem = os.path.splitext(target)[0]
        taken = os.path.basename(stem) + ".py" in beside
        with open(f"{stem}_mel.py" if taken else f"{stem}.py", "w", encoding="utf-8", newline="\n") as made:
            made.write(python)
    return report


def _seen(path):
    """{file: what it does with the tool's other files} for every Python file under a folder."""
    from maya._translate.facts import Foreign, seen_from_outside

    out = {}
    for base, _, files in os.walk(path):
        for f in files:
            text = _read(os.path.join(base, f))[0] if f.endswith(".py") else None
            if text is not None:
                try:
                    with warnings.catch_warnings():
                        warnings.simplefilter("ignore", SyntaxWarning)
                        out[os.path.join(base, f)] = seen_from_outside(ast.parse(text.lstrip("\ufeff")))
                except SyntaxError:
                    out[os.path.join(base, f)] = Foreign(fields="*", names=_WORDS.findall(text), stars=_WORDS.findall(text) if "import *" in text else ())
    return out


def _by_others(seen):
    """A function giving what every file but one does, from what each does."""
    from maya._translate.facts import Foreign

    kinds = ("fields", "names", "stars")
    counts = {k: collections.Counter(n for s in seen.values() for n in getattr(s, k)) for k in kinds}
    every = {k: frozenset(c) for k, c in counts.items()}

    def others(path):
        own = seen.get(path) or Foreign()
        return Foreign(*(every[k] - {n for n in getattr(own, k) if counts[k][n] == 1} for k in kinds))

    return others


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
    reports, by_others = {}, _by_others(_seen(path))
    for base, dirs, files in os.walk(path):
        dirs[:] = [d for d in dirs if d not in ("__pycache__", ".git")]
        for f in files:
            full = os.path.join(base, f)
            rel = os.path.relpath(full, path)
            target = os.path.join(out, rel)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            if f.endswith(".mel"):
                reports[rel] = _mel_file(full, target, files)
            if not f.endswith(".py"):
                shutil.copyfile(full, target)
                continue
            text, encoding = _read(full)
            if text is None:
                reports[rel] = _empty("its encoding can't be read")
                shutil.copyfile(full, target)
                continue
            text, reports[rel] = source(text, by_others(full), _module_name(full))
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
    suggested = sum(len(r.get("suggested", ())) for r in reports.values())
    if suggested:
        out.append(f"{suggested} calls left on Maya's modules have a likely Lila call in their TODO, to check and take by hand")
    out += [f"{APIS.get(api, api)}: {done} converted, {left} left" for api, (done, left) in sorted(totals(reports).items())]
    return "\n".join(out)


def _shown(api, name):
    return f"maya.cmds.{name}" if api in ("cmds", "cmds from MEL") else f"{api}.{name}" if api in ("pymel", "OpenMaya") else name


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
