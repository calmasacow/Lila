"""maya.OpenMayaMPx: plugin classes import and subclass, and raise unsupported when used."""

from maya import _om
from maya._om.core import unsupported

_om.publish(globals(), 1, "mpx")


def asMPxPtr(obj):
    raise unsupported("OpenMayaMPx.asMPxPtr")


asHashable = asMPxPtr
__getattr__ = _om.missing("OpenMayaMPx")
