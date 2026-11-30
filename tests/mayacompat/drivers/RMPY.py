import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import _kit as kit  # noqa: E402
from maya import cmds, mel  # noqa: E402


def imports(root):
    kit.add_path(root, "..")
    import RMPY.nameConvention  # noqa: F401
    import RMPY.rig.rigBase  # noqa: F401


def mel_scripts(root):
    os.environ["MAYA_SCRIPT_PATH"] += ";" + ";".join(f for f, _, files in os.walk(root) if any(x.endswith(".mel") for x in files))
    failed = []
    for folder, _, files in os.walk(root):
        for f in files:
            if f.endswith(".mel") and "NameConvention.mel\"" not in open(os.path.join(folder, f), errors="replace").read() and f not in ("RMSpine.mel", "RMCreateCharacterBypedBones.mel", "RMRiggOrder.mel"):
                try:
                    mel.eval('source "%s"' % os.path.join(folder, f).replace("\\", "/"))
                except Exception as e:
                    failed.append(f"{f}: {str(e).split(chr(10))[-1][:100]}")
    assert not failed, f"{len(failed)}: " + " | ".join(failed[:6])


STEPS = [imports, mel_scripts]
