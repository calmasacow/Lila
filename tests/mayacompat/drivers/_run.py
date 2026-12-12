"""Runs one driver inside lilabatch: _run.py <driver.py> <tool folder> <result.json>."""

import json
import os
import runpy
import sys
import traceback

driver, folder, result = sys.argv[1:4]
state = {"steps": [], "unsupported": {}, "calls": {}, "running": "import maya"}


def save():
    import _lila

    state["unsupported"] = _lila.maya.unsupported_log()
    state["calls"] = _lila.maya.call_log()
    with open(result, "w", encoding="utf-8") as f:
        json.dump(state, f, indent=1)


def step(name, fn, *args):
    state["running"] = name
    save()
    try:
        fn(*args)
        state["steps"].append({"name": name, "ok": True})
    except (Exception, SystemExit) as e:
        traceback.print_exc()
        last = traceback.extract_tb(e.__traceback__)[-1]
        where = f"{last.filename.replace(chr(92), '/').split('/')[-1]}:{last.lineno}"
        state["steps"].append({"name": name, "ok": False, "error": f"{type(e).__name__}: {e} ({where})"})
    save()


sys.argv = [""]
try:
    from PySide6 import QtWidgets

    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])
    window = QtWidgets.QMainWindow()
    window.setObjectName("LilaMainWindow")
except ImportError:
    app = None

from maya import cmds  # noqa: E402

if app:
    from maya._ui import core

    core._main_window = window
# The tools' own dependencies (pyblish-base, qtpy, pymel), installed beside the corpus.
deps = os.environ.get("LILA_MAYA_DEPS") or os.path.join(os.path.dirname(folder), "_deps")
if os.path.isdir(deps):
    sys.path.insert(0, deps)



def block_maya():
    """Maya's packages stop being importable from the tool's own files. The driver, which builds the test scene, keeps them."""
    import builtins

    real, home, seen = builtins.__import__, os.path.normcase(os.path.abspath(folder)), set()
    state["needs"] = []

    def guarded(name, globals=None, locals=None, fromlist=(), level=0):
        root = name.partition(".")[0]
        if level == 0 and root in ("maya", "pymel") and globals:
            path = os.path.normcase(os.path.abspath(globals.get("__file__") or ""))
            if path.startswith(home + os.sep):
                for what in [f"{name}.{f}" for f in fromlist or ()] or [name]:
                    if (what, path) not in seen:
                        seen.add((what, path))
                        state["needs"].append([what, os.path.relpath(path, home)])
                raise ImportError(f"{name} is blocked")
        return real(name, globals, locals, fromlist, level)

    builtins.__import__ = guarded


if os.environ.get("LILA_BLOCK_MAYA"):
    block_maya()
space = runpy.run_path(driver)
state["count"] = len(space["STEPS"])
for fn in space["STEPS"]:
    cmds.file(new=True, force=True)
    step(fn.__name__, fn, folder.replace("\\", "/"))

if app:
    # A thread a tool left running (Studio Library looks for an update) would take the process down with it.
    import gc

    from PySide6 import QtCore

    for thread in [o for o in gc.get_objects() if isinstance(o, QtCore.QThread)]:
        if thread.isRunning():
            thread.wait(20000)
