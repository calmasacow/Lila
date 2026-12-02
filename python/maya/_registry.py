"""How Python-written commands join maya.cmds and MEL: @command(name, flags...) over a function taking a parsed Call."""

import _lila

import maya
from maya import cmds

CREATE, QUERY, EDIT = 1, 2, 4
ALL = CREATE | QUERY | EDIT


class Flag:
    def __init__(self, name, short="", type="bool", modes=ALL, multi=False, count=1, query_value=False):
        self.name, self.short, self.type, self.modes = name, short, type, modes
        self.multi, self.count, self.query_value = multi, count, query_value

    def row(self):
        return (self.name, self.short, self.type, self.modes, self.multi, self.count, self.query_value)


class Call:
    """One call: mode ("create", "query" or "edit"), positional objects, and flags by long name."""

    def __init__(self, name, mode, objects, flags):
        self.name, self.mode, self.objects, self.flags = name, mode, objects, flags

    @property
    def query(self):
        return self.mode == "query"

    @property
    def edit(self):
        return self.mode == "edit"

    def has(self, flag):
        return flag in self.flags

    def get(self, flag, default=None):
        return self.flags.get(flag, default)

    def names(self):
        """Positional objects flattened to strings."""
        out = []

        def take(v):
            if isinstance(v, (list, tuple)):
                for x in v:
                    take(x)
            elif v is not None:
                out.append(str(v))

        take(self.objects)
        return out

    def targets(self):
        """names(), or the selection when there are none."""
        return self.names() or cmds.ls(selection=True, long=True)

    def unsupported(self, *names):
        """Raises for flags given that the command takes but can't honour."""
        for n in names:
            if self.flags.get(n) not in (None, False):
                raise maya.unsupported(f"cmds.{self.name}: flag '{n}'")


MODES = {"create": CREATE, "query": QUERY, "edit": EDIT}


TYPES = {"b": "bool", "i": "int", "f": "float", "s": "string", "v": "vec3", "t": "tuple", "r": "range", "l": "list", "a": "any", "c": "script"}


def flags(spec):
    """Flags from text: "long:short:type[:modes]" words, type a letter of TYPES with * for multi and a digit for a tuple's
    size, modes letters of c, q, e (all of them when left out) with ! when the value is given in query mode too."""
    out = []
    for word in spec.split():
        long, short, kind, modes = (word.split(":") + ["", ""])[:4]
        kind = kind or "b"
        count = int("".join(ch for ch in kind if ch.isdigit()) or 1)
        bits = sum(v for k, v in (("c", CREATE), ("q", QUERY), ("e", EDIT)) if k in modes) or ALL
        out.append(Flag(long, short, TYPES[kind[0]], bits, "*" in kind, count, "!" in modes))
    return out


def command(name, *flags, undo=False):
    """Registers a function as a command. With undo, everything one call changes is one undo step."""
    table = {}
    for f in flags:
        table[f.name] = f
        if f.short:
            table[f.short] = f

    def decorate(fn):
        def run(*objects, **given):
            query = any(given.pop(k, False) for k in ("query", "q") if k not in table)
            edit = any(given.pop(k, False) for k in ("edit", "e") if k not in table)
            mode = "query" if query else "edit" if edit else "create"
            parsed = {}
            for key, value in given.items():
                f = table.get(key)
                if f is None:
                    raise maya.unsupported(f"cmds.{name}: flag '{key}'")
                if not f.modes & MODES[mode]:
                    raise maya.unsupported(f"cmds.{name}: flag '{f.name}' in {mode} mode")
                if f.multi and not (query and not f.query_value):
                    wide = f.type in ("tuple", "vec3", "range")
                    if not isinstance(value, (list, tuple)):
                        # Vectors and points of other libraries are sequences too.
                        value = list(value) if hasattr(value, "__iter__") and not isinstance(value, (str, dict)) else [value]
                        if wide and value and not hasattr(value[0], "__iter__"):
                            value = [value]
                    elif wide and value and (isinstance(value[0], str) or not hasattr(value[0], "__iter__")):
                        value = [value]
                parsed[f.name] = value
            call = Call(name, mode, list(objects), parsed)
            if not undo or query:
                return fn(call)
            _lila.execute("undoInfo", {"openChunk": True, "chunkName": name})
            try:
                return fn(call)
            finally:
                _lila.execute("undoInfo", {"closeChunk": True})

        run.__name__ = run.__qualname__ = name
        run.__doc__ = fn.__doc__
        cmds._register(name, [f.row() for f in flags], run)
        return run

    return decorate
