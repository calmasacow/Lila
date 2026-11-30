"""Rewrites Maya Python tools as Lila scripts, one way, for studios that have left Maya.

Only calls with an exact Lila equivalent change. The rest stay on maya.cmds, which keeps working in Lila, marked
"# TODO(lila)" and listed in the report. Comments and formatting are kept: just the calls' own text is replaced.

    from maya import translate
    text, report = translate.source(open("tool.py").read())
    translate.folder("X:/tools", "X:/tools_lila")
"""

import ast
import os

# Attributes whose value is one number, string or bool: getAttr gives the same in both.
SCALARS = {"tx", "ty", "tz", "rx", "ry", "rz", "sx", "sy", "sz", "v", "visibility"} | {
    f"{v}{a}" for v in ("translate", "rotate", "scale", "jointOrient", "rotatePivot", "scalePivot") for a in "XYZ"}

LONG = {"q": "query", "e": "edit", "n": "name", "p": "parent", "ss": "skipSelect", "sl": "selection", "l": "long", "r": "replace", "add": "add",
        "cl": "clear", "w": "world", "em": "empty", "f": "force", "ws": "worldSpace", "t": "translation", "ock": "openChunk", "cck": "closeChunk",
        "cn": "chunkName", "typ": "type"}

MODULES = {"PySide2": "PySide6", "shiboken2": "shiboken6"}


class Call:
    def __init__(self, node, text, name):
        self.name = name
        self.args = [text(a) for a in node.args]
        self.nodes = node.args
        self.flags, self.clear = {}, not any(isinstance(a, ast.Starred) for a in node.args)
        for k in node.keywords:
            if k.arg is None:
                self.clear = False
                continue
            self.flags[LONG.get(k.arg, k.arg)] = (text(k.value), k.value)

    def true(self, flag):
        value = self.flags.get(flag)
        return value is not None and isinstance(value[1], ast.Constant) and value[1].value in (True, 1)

    def only(self, *flags):
        return self.clear and set(self.flags) <= set(flags)

    def text(self, flag):
        return self.flags[flag][0]


def _attr_of(node):
    """The attribute a plug argument names when its text says so, "" when it doesn't."""
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value.rpartition(".")[2]
    if isinstance(node, ast.BinOp) and isinstance(node.op, (ast.Add, ast.Mod)):
        return _attr_of(node.right if isinstance(node.op, ast.Add) else node.left)
    if isinstance(node, ast.JoinedStr) and node.values and isinstance(node.values[-1], ast.Constant):
        return str(node.values[-1].value).rpartition(".")[2]
    if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "format":
        return _attr_of(node.func.value)
    return ""


def _obj_exists(c):
    if len(c.args) == 1 and c.only():
        return f"exists({c.args[0]})", "exists"


def _get_attr(c):
    if len(c.args) == 1 and c.only() and _attr_of(c.nodes[0]) in SCALARS:
        return f"getAttr({c.args[0]})", "getAttr"


def _set_attr(c):
    if len(c.args) in (2, 4) and c.only("lock") and (len(c.args) == 4 or _attr_of(c.nodes[0]) in SCALARS):
        flags = f", lock={c.text('lock')}" if "lock" in c.flags else ""
        return f"setAttr({', '.join(c.args)}{flags})", "setAttr"


def _create_node(c):
    if len(c.nodes) == 1 and isinstance(c.nodes[0], ast.Constant) and c.nodes[0].value in ("transform", "joint", "multiplyDivide", "condition", "reverse",
                                                                                          "clamp", "multMatrix", "decomposeMatrix", "composeMatrix") \
            and c.only("name", "parent", "skipSelect"):
        flags = "".join(f", {f}={c.text(f)}" for f in ("name", "parent", "skipSelect") if f in c.flags)
        return f"createNode({c.args[0]}{flags})", "createNode"


def _delete(c):
    if len(c.args) == 1 and c.only():
        return f"delete({c.args[0]})", "delete"


def _rename(c):
    if len(c.args) == 2 and c.only():
        return f"rename({c.args[0]}, {c.args[1]})", "rename"


def _xform(c):
    if len(c.args) != 1 or not c.only("query", "worldSpace", "translation") or not c.true("worldSpace") or "translation" not in c.flags:
        return None
    if c.true("query"):
        return f"list(node({c.args[0]}).world_position)", "node"
    if "query" not in c.flags:
        return f"xform({c.args[0]}, worldSpace=True, translation={c.text('translation')})", "xform"


def _undo_info(c):
    if not c.args and c.only("openChunk", "closeChunk", "chunkName"):
        return f"undoInfo({', '.join(f'{f}={c.text(f)}' for f in c.flags)})", "undoInfo"


def _warning(c):
    if len(c.args) == 1 and c.only():
        return f"print('# Warning:', {c.args[0]})", None


def _error(c):
    return None


RULES = {"objExists": _obj_exists, "getAttr": _get_attr, "setAttr": _set_attr, "createNode": _create_node, "delete": _delete, "rename": _rename,
         "xform": _xform, "undoInfo": _undo_info, "warning": _warning}


class _Pass(ast.NodeVisitor):
    """Collects replacements over one module."""

    def __init__(self, text):
        self.text = text
        self.lines = text.splitlines(keepends=True)
        self.starts = [0]
        for line in self.lines:
            self.starts.append(self.starts[-1] + len(line))
        self.modules = {}
        self.edits, self.todo, self.used = [], [], set()
        self.converted = self.kept = 0
        self.ui = False

    def offset(self, line, column):
        # ast counts columns in UTF-8 bytes.
        return self.starts[line - 1] + len(self.lines[line - 1].encode("utf-8")[:column].decode("utf-8"))

    def span(self, node):
        return self.offset(node.lineno, node.col_offset), self.offset(node.end_lineno, node.end_col_offset)

    def source(self, node):
        a, b = self.span(node)
        inner = sorted((e for e in self.edits if a <= e[0] and e[1] <= b), reverse=True)
        out = self.text[a:b]
        for s, e, new in inner:
            out = out[: s - a] + new + out[e - a :]
        return out

    def replace(self, node, new):
        a, b = self.span(node)
        self.edits = [e for e in self.edits if not (a <= e[0] and e[1] <= b)]
        self.edits.append((a, b, new))

    def visit_Import(self, node):
        for a in node.names:
            if a.name in ("maya.cmds", "maya.OpenMayaUI"):
                self.modules[a.asname or a.name] = a.name
            self._rename_module(node, a.name)

    def visit_ImportFrom(self, node):
        for a in node.names:
            full = f"{node.module}.{a.name}"
            if full in ("maya.cmds", "maya.OpenMayaUI"):
                self.modules[a.asname or a.name] = full
        if node.module:
            self._rename_module(node, node.module)

    def _rename_module(self, node, name):
        root = name.split(".")[0]
        if root in MODULES:
            a, b = self.span(node)
            at = self.text.index(root, a, b)
            self.edits.append((at, at + len(root), MODULES[root]))
            self.converted += 1

    def module_of(self, node):
        parts = []
        while isinstance(node, ast.Attribute):
            parts.append(node.attr)
            node = node.value
        return self.modules.get(".".join([node.id, *reversed(parts)])) if isinstance(node, ast.Name) else None

    def visit_Call(self, node):
        self.generic_visit(node)
        func = node.func
        name = func.attr if isinstance(func, ast.Attribute) else getattr(func, "id", "")
        # wrapInstance(int(MQtUtil.mainWindow()), QWidget) is how tools find the main window.
        if name == "wrapInstance" and node.args and "MQtUtil.mainWindow()" in self.source(node.args[0]).replace(" ", ""):
            self.replace(node, "_lila_ui.main_window()")
            self.ui = True
            self.converted += 1
            return
        if not isinstance(func, ast.Attribute) or self.module_of(func.value) != "maya.cmds":
            return
        rule = RULES.get(name)
        made = rule(Call(node, self.source, name)) if rule else None
        if made is None:
            self.kept += 1
            self.todo.append((node.lineno, name))
            return
        new, import_name = made
        self.replace(node, new)
        self.converted += 1
        if import_name:
            self.used.add(import_name)


def source(text):
    """(translated text, report) of one Python file. The report: {"converted", "kept", "todo": [(line, command)], "error"}."""
    try:
        tree = ast.parse(text)
    except SyntaxError as e:
        return text, {"converted": 0, "kept": 0, "todo": [], "error": f"not Python 3: {e.msg} (line {e.lineno})"}
    p = _Pass(text)
    p.visit(tree)
    # Names the file uses for things of its own would hide Lila's.
    taken = {n.id for n in ast.walk(tree) if isinstance(n, ast.Name)} | {n.name for n in ast.walk(tree) if isinstance(n, (ast.FunctionDef, ast.ClassDef))}
    clash = {n: f"lila_{n}" for n in p.used if n in taken}
    out = text
    for a, b, new in sorted(p.edits, reverse=True):
        for name, alias in clash.items():
            for opening in (f"{name}(", f"list({name}("):
                if new.startswith(opening):
                    new = new.replace(f"{name}(", f"{alias}(", 1)
        out = out[:a] + new + out[b:]
    lines = out.splitlines(keepends=True)
    if out.count("\n") == text.count("\n"):
        for line, name in {line: name for line, name in reversed(p.todo)}.items():
            body = lines[line - 1].rstrip("\r\n")
            end = lines[line - 1][len(body):]
            if "#" not in body and not body.endswith("\\") and body.count('"""') % 2 == 0 and body.count("'''") % 2 == 0 and _outside_string(tree, line):
                lines[line - 1] = f"{body}  # TODO(lila): maya.cmds.{name}{end}"
    header = []
    if p.used:
        names = ", ".join(f"{n} as {clash[n]}" if n in clash else n for n in sorted(p.used))
        header.append(f"from lila.ops import {names}\n" if not p.used & {"exists", "node"} else "")
        if not header[0]:
            header = []
            for module, group in (("lila", p.used & {"exists", "node"}), ("lila.ops", p.used - {"exists", "node"})):
                if group:
                    names = ", ".join(f"{n} as {clash[n]}" if n in clash else n for n in sorted(group))
                    header.append(f"from {module} import {names}\n")
    if p.ui:
        header.append("from lila import ui as _lila_ui\n")
    if header:
        at = _header_line(tree)
        lines[at:at] = header
    return "".join(lines), {"converted": p.converted, "kept": p.kept, "todo": sorted(p.todo), "error": None}


def _outside_string(tree, line):
    """False inside a string that runs over several lines, where a comment would become part of the text."""
    return not any(isinstance(n, (ast.Constant, ast.JoinedStr)) and n.lineno <= line < n.end_lineno for n in ast.walk(tree) if hasattr(n, "lineno"))


def _header_line(tree):
    """Where imports may go: after the docstring and any __future__ imports."""
    at = 0
    for n in tree.body:
        if isinstance(n, ast.Expr) and isinstance(n.value, ast.Constant) and isinstance(n.value.value, str) and at == 0:
            at = n.end_lineno
        elif isinstance(n, ast.ImportFrom) and n.module == "__future__":
            at = n.end_lineno
        else:
            break
    return at


def folder(path, out):
    """Translates every .py under a folder into another, copying what it can't translate. Returns {file: report}."""
    import shutil

    path, out = os.path.abspath(path), os.path.abspath(out)
    if os.path.commonpath([path, out]) == path:
        raise ValueError("the output folder can't be inside the source folder")
    reports = {}
    for base, dirs, files in os.walk(path):
        dirs[:] = [d for d in dirs if d not in ("__pycache__", ".git")]
        for f in files:
            full = os.path.join(base, f)
            rel = os.path.relpath(full, path)
            target = os.path.join(out, rel)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            if not f.endswith(".py"):
                shutil.copyfile(full, target)
                if f.endswith(".mel"):
                    reports[rel] = {"converted": 0, "kept": 0, "todo": [], "error": "MEL is not translated; it runs as it is"}
                continue
            with open(full, encoding="utf-8", newline="") as source_file:
                try:
                    text, report = source(source_file.read())
                except UnicodeDecodeError:
                    text, report = None, {"converted": 0, "kept": 0, "todo": [], "error": "not UTF-8"}
            if text is None:
                shutil.copyfile(full, target)
            else:
                with open(target, "w", encoding="utf-8", newline="") as made:
                    made.write(text)
            reports[rel] = report
    return reports


def summary(reports):
    """The report as text: what converted per file, and what is left on maya.cmds."""
    out = []
    for name, r in sorted(reports.items()):
        out.append(f"{name}: {r['error']}" if r["error"] else f"{name}: {r['converted']} converted, {r['kept']} left")
        out += [f"    line {line}: {command}" for line, command in r["todo"]]
    converted, kept = sum(r["converted"] for r in reports.values()), sum(r["kept"] for r in reports.values())
    return "\n".join(out + [f"{len(reports)} files: {converted} calls converted, {kept} left on maya.cmds"])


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
