"""Behavioral policy and wiring regressions for live-window adoption."""
from __future__ import annotations

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

PRODUCT = Path(__file__).resolve().parents[1]
REGRESSION = PRODUCT / "tests" / "test_native_live_adoption.cpp"
ADAPTERS = (PRODUCT / "native" / "lens_native.cpp", PRODUCT / "native" / "lens_057.cpp")


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1 : index]
    raise AssertionError(f"unterminated function body: {signature}")


def block_body(source: str, statement: str) -> str:
    start = source.index(statement)
    opening = source.index("{", start)
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1 : index]
    raise AssertionError(f"unterminated block: {statement}")


class NativeLiveAdoptionTests(unittest.TestCase):
    def test_policy_regression_compiles_and_executes(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        with tempfile.TemporaryDirectory(prefix="lens-live-adoption-") as temp:
            executable = Path(temp) / "live-adoption-regression"
            build = subprocess.run(
                compiler
                + [
                    "-std=c++23",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(REGRESSION),
                    "-o",
                    str(executable),
                ],
                text=True,
                capture_output=True,
                check=False,
                timeout=60,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            result = subprocess.run(
                [str(executable)],
                text=True,
                capture_output=True,
                check=False,
                timeout=10,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("duplicate, expired address, fullscreen, off restoration", result.stdout)

    def test_both_adapters_snapshot_once_and_share_idempotent_enrollment(self):
        for path in ADAPTERS:
            with self.subTest(adapter=path.name):
                source = path.read_text(encoding="utf-8")
                init = function_body(source, "PLUGIN_INIT(HANDLE handle)")
                self.assertEqual(init.count("Desktop::windowState()->windows()"), 1)
                snapshot = init.index("const auto startupWindows")
                self.assertLess(init.index("installHooks(handle)"), snapshot)
                self.assertLess(init.index("g_openListener"), snapshot)
                self.assertLess(init.index("g_fullscreenListener"), snapshot)
                self.assertIn("for (const auto& window : startupWindows)", init[snapshot:])
                self.assertIn("beginWindow(window)", init[snapshot:])

                begin = function_body(source, "void beginWindow(")
                duplicate_guard = "Lens::hasLiveEnrollment(g_windows, window)"
                self.assertIn(duplicate_guard, begin)
                self.assertLess(begin.index(duplicate_guard), begin.index("WindowScale state"))
                self.assertIn("g_windows.emplace(window.get(), std::move(state))", begin)

                fullscreen = block_body(begin, "if (disposition == Lens::WindowDisposition::FullscreenSuspended)")
                self.assertIn("Lens::suspendWindow(state, now)", fullscreen)
                self.assertIn("g_windows.emplace(window.get(), std::move(state))", fullscreen)
                self.assertIn("return", fullscreen)
                self.assertNotIn("sendWindowSize", fullscreen)
                self.assertIn("WindowDisposition::Ineligible", begin)

                exit_body = function_body(source, "void PLUGIN_EXIT()")
                self.assertLess(exit_body.index("g_windows.clear()"), exit_body.index("Lens::restoreWindow("))
                self.assertIn("entry.suspended", exit_body)
                self.assertIn("window->sendWindowSize(true)", exit_body)
                self.assertIn("g_pHyprRenderer->damageWindow(window, true)", exit_body)
                self.assertLess(exit_body.index("window->sendWindowSize(true)"), exit_body.index("damageWindow(window, true)"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
