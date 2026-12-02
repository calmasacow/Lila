"""maya.translate: golden rewrites, and a tool that does the same before and after."""

import sys
import unittest

from maya import cmds, translate


class Translate(unittest.TestCase):
    def one(self, line, imports="from maya import cmds\n"):
        text, report = translate.source(imports + line + "\n")
        return text.splitlines()[-1], report

    def test_rules(self):
        for before, after in (
            ('cmds.objExists("a")', 'exists("a")'),
            ('cmds.getAttr(n + ".tx")', 'getAttr(n + ".tx")'),
            ('cmds.setAttr(f"{n}.t", 1, 2, 3)', 'setAttr(f"{n}.t", 1, 2, 3)'),
            ('cmds.createNode("transform", n="x", ss=True)', 'createNode("transform", name="x", skipSelect=True)'),
            ('cmds.xform(n, q=True, ws=True, t=True)', "list(node(n).world_position)"),
            ('cmds.delete(cmds.createNode("joint"))', 'delete(createNode("joint"))'),
            ("cmds.undoInfo(ock=True, cn='x')", "undoInfo(openChunk=True, chunkName='x')"),
        ):
            line, report = self.one(before)
            self.assertEqual(line, after)
            self.assertEqual(report["kept"], 0)

    def test_left_alone(self):
        for line in ('cmds.getAttr(n + ".translate")', "cmds.setAttr(plug, **flags)", 'cmds.xform(n, q=True, t=True)', 'cmds.createNode(kind)'):
            got, report = self.one(line)
            self.assertTrue(got.startswith(line + "  # TODO(lila): maya.cmds."), got)
            self.assertEqual(report["kept"], 1)

    def test_names_of_its_own(self):
        text, _ = translate.source('from maya import cmds\n\ndef delete(x):\n    cmds.delete(x)\n')
        self.assertIn("from lila.ops import delete as lila_delete", text)
        self.assertIn("    lila_delete(x)", text)

    def test_modules(self):
        line, _ = self.one("from PySide2 import QtWidgets")
        self.assertEqual(line, "from PySide6 import QtWidgets")
        text, _ = translate.source("import maya.OpenMayaUI as omui\nfrom shiboken2 import wrapInstance\nw = wrapInstance(int(omui.MQtUtil.mainWindow()), QWidget)\n")
        self.assertIn("w = _lila_ui.main_window()", text)

    def test_docstring_and_comments_stay(self):
        text, _ = translate.source('"""Doc."""\nfrom maya import cmds\n\n# why\ncmds.delete("a")  # this\n')
        self.assertTrue(text.startswith('"""Doc."""\nfrom lila.ops import delete\n'))
        self.assertIn('# why\ndelete("a")  # this\n', text)

    def test_not_python_3(self):
        text, report = translate.source("print 'x'\n")
        self.assertEqual(text, "print 'x'\n")
        self.assertIn("not Python 3", report["error"])

    def test_does_the_same(self):
        tool = '''
from maya import cmds

def build():
    top = cmds.createNode("transform", name="top")
    kid = cmds.createNode("transform", name="kid", parent=top)
    cmds.setAttr(top + ".tx", 3)
    cmds.setAttr(kid + ".t", 1, 2, 0)
    cmds.rename(kid, "renamed")
    return [round(v, 6) for v in cmds.xform("renamed", query=True, worldSpace=True, translation=True)], cmds.getAttr("top.tx"), cmds.objExists("kid")
'''
        results = []
        for text in (tool, translate.source(tool)[0]):
            cmds.file(new=True, force=True)
            space = {}
            exec(compile(text, "tool", "exec"), space)
            results.append(space["build"]())
        self.assertEqual(results[0], ([4.0, 2.0, 0.0], 3.0, False))
        self.assertEqual(results[0], results[1])


result = unittest.TextTestRunner(stream=sys.stdout).run(unittest.defaultTestLoader.loadTestsFromTestCase(Translate))
if not result.wasSuccessful():
    raise SystemExit(1)
