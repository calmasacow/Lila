"""Calls every maya.cmds command the layer has with each flag alone, in each mode it takes, on a small scene, and lists the
Python errors (IndexError, TypeError, KeyError ...) that came out where Maya gives its own error, and queries that made or
deleted nodes.

LILA_CONFIG_DIR=<scratch> lilabatch -b scripts/maya_command_fuzz.py -- [command ...]
Takes about ten minutes for every command. Exits 1 when anything is listed.
"""

import os
import sys
import traceback

if not os.environ.get("LILA_CONFIG_DIR"):
    sys.exit("maya_command_fuzz.py: set LILA_CONFIG_DIR to a scratch folder first; commands change preferences")

import _lila  # noqa: E402
from maya import cmds  # noqa: E402

# Dialogs and windows that wait, file and preference writers, and commands that run other code.
SKIP = {"file", "sysFile", "quit", "confirmDialog", "promptDialog", "fileDialog", "fileDialog2", "layoutDialog", "progressWindow",
        "loadPlugin", "unloadPlugin", "scriptJob", "evalDeferred", "showWindow", "deleteUI", "workspace", "savePrefs", "saveShelf",
        "loadPrefObjects", "commandPort", "python", "eval", "source", "evalEcho", "refresh", "pause", "help", "launch", "exportEdits",
        "loadUI", "dirmap", "colorEditor", "warning", "error", "undo", "redo", "flushUndo", "about", "date", "memory", "system",
        "getFileList", "filePathEditor", "internalVar", "optionVar", "reference", "referenceQuery", "namespace", "playblast", "renderSettings",
        "dgdirty", "dgeval"}
VALUES = {"bool": [True], "int": [1, 0], "float": [1.5], "string": ["c", "x"], "vec3": [(1, 2, 3)], "script": [lambda *a: None], "time": [1]}
TARGETS = (["c"], [], ["c.vtx[1]"], ["j"], ["cv"], ["l"], ["c", "j"], ["c.e[2]"])
PYTHON_ERRORS = (TypeError, IndexError, KeyError, AttributeError, ZeroDivisionError, UnboundLocalError, NameError, AssertionError)


def scene():
    cmds.file(new=True, force=True)
    cmds.polyCube(name="c")
    cmds.select(clear=True)
    cmds.joint(name="j")
    cmds.curve(name="cv", p=[(0, 0, 0), (1, 1, 0), (2, 0, 0), (3, 1, 0)])
    cmds.spaceLocator(name="l")
    cmds.setKeyframe("c", attribute="tx", time=1, value=0)
    cmds.setKeyframe("c", attribute="tx", time=5, value=2)
    cmds.select("c")


def main(only):
    seen = {}
    table = _lila.maya.commands()
    for name in sorted(table):
        if name in SKIP or (only and name not in only):
            continue
        for row in table[name]:
            flag, modes, kind, query_value = row[0], row[2], row[4], row[6]
            for mode, bit in (("create", 1), ("query", 2), ("edit", 4)):
                values = VALUES.get(kind, []) if mode != "query" or query_value else [True]
                if not modes & bit:
                    continue
                for value in values:
                    for target in TARGETS:
                        try:
                            scene()
                            before = len(cmds.ls()) if mode == "query" else None
                            getattr(cmds, name)(*target, **{flag: value, **({mode: True} if mode != "create" else {})})
                            if before is not None and len(cmds.ls()) != before:
                                seen.setdefault((name, flag, mode, "query changed the scene"), [])
                        except PYTHON_ERRORS as e:
                            seen.setdefault((name, flag, mode, type(e).__name__), traceback.format_exc().strip().splitlines()[-3:])
                        except Exception:
                            pass
    for (name, flag, mode, kind), tb in sorted(seen.items()):
        print(f"{name} -{flag} ({mode}): {kind} | {' / '.join(x.strip() for x in tb)[:300]}")
    print(f"{len(seen)} found")
    return 1 if seen else 0


sys.exit(main(sys.argv[1:]))
