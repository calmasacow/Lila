import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import _kit as kit  # noqa: E402
from maya import cmds  # noqa: E402


def imports(root):
    kit.add_path(root, "scripts")
    kit.import_all(kit.modules_in(os.path.join(root, "scripts", "timeline_marker"), "timeline_marker"))


STEPS = [imports]
