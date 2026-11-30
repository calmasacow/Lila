import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import _kit as kit  # noqa: E402
from maya import cmds  # noqa: E402


def imports(root):
    kit.add_path(root, "CSGO Maya Plugin")
    kit.import_all(["MP_Tools", "MP_Tools.CSGOTool_v002"])


STEPS = [imports]
