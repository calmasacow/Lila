"""What the Pythons Maya 2022 to 2026 ship (3.7 to 3.11) had and Lila's newer one dropped: the imp module, the collections
aliases of collections.abc and unittest's makeSuite. Installed when maya is imported, for tools written against them."""

import collections
import collections.abc
import importlib
import importlib.util
import sys
import types


def _imp():
    imp = types.ModuleType("imp", "reload, find_module and load_source, as Python 3.11's imp had them.")
    imp.reload = importlib.reload

    def load_source(name, path, file=None):
        spec = importlib.util.spec_from_file_location(name, path)
        module = importlib.util.module_from_spec(spec)
        sys.modules[name] = module
        spec.loader.exec_module(module)
        return module

    def find_module(name, path=None):
        spec = importlib.util.find_spec(name)
        if spec is None:
            raise ImportError(f"No module named {name!r}")
        return None, spec.origin, ("", "", 0)

    imp.load_source, imp.find_module = load_source, find_module
    return imp


def install():
    if "imp" not in sys.modules:
        sys.modules["imp"] = _imp()
    for name in ("Mapping", "MutableMapping", "Sequence", "MutableSequence", "Iterable", "Iterator", "Callable", "Set", "MutableSet", "Hashable"):
        if not hasattr(collections, name):
            setattr(collections, name, getattr(collections.abc, name))
    # Python 3.13 folded logging's private lock functions away; libraries of the time called them.
    import logging

    if not hasattr(logging, "_acquireLock"):
        logging._acquireLock = logging._lock.acquire
        logging._releaseLock = logging._lock.release
    # Python 3.13 dropped unittest's module-level loader helpers; tools' own test files still call them.
    import unittest

    if not hasattr(unittest, "makeSuite"):

        def _loader(prefix, sortUsing, suiteClass=None):
            loader = unittest.TestLoader()
            loader.testMethodPrefix = prefix
            if sortUsing is not None:
                loader.sortTestMethodsUsing = sortUsing
            if suiteClass is not None:
                loader.suiteClass = suiteClass
            return loader

        unittest.makeSuite = lambda testCaseClass, prefix="test", sortUsing=None, suiteClass=unittest.TestSuite: _loader(
            prefix, sortUsing, suiteClass).loadTestsFromTestCase(testCaseClass)
        unittest.getTestCaseNames = lambda testCaseClass, prefix, sortUsing=None: _loader(prefix, sortUsing).getTestCaseNames(testCaseClass)
        unittest.findTestCases = lambda module, prefix="test", sortUsing=None, suiteClass=unittest.TestSuite: _loader(
            prefix, sortUsing, suiteClass).loadTestsFromModule(module)
