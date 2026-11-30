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
deps = os.path.join(os.path.dirname(folder), "_deps")
if os.path.isdir(deps):
    sys.path.insert(0, deps)

space = runpy.run_path(driver)
state["count"] = len(space["STEPS"])
for fn in space["STEPS"]:
    cmds.file(new=True, force=True)
    step(fn.__name__, fn, folder.replace("\\", "/"))
