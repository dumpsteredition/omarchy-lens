"""Focused executable and adapter-wiring regression for fullscreen suspension."""
from __future__ import annotations

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

PRODUCT = Path(__file__).resolve().parents[1]
POLICY = PRODUCT / "native" / "lens_policy.hpp"
ADAPTERS = (PRODUCT / "native" / "lens_native.cpp", PRODUCT / "native" / "lens_057.cpp")
REGRESSION = PRODUCT / "tests" / "test_native_fullscreen_return.cpp"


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


class NativeFullscreenReturnTests(unittest.TestCase):
    def test_policy_regression_compiles_and_executes(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        with tempfile.TemporaryDirectory(prefix="lens-fullscreen-return-") as temp:
            executable = Path(temp) / "fullscreen-return-regression"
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
            self.assertIn("3 return cycles", result.stdout)

    def test_both_pinned_adapters_suspend_but_do_not_forget_fullscreen(self):
        policy = POLICY.read_text(encoding="utf-8")
        self.assertIn("enum class WindowDisposition", policy)
        self.assertIn("suspendWindow", policy)
        self.assertIn("resumeWindow", policy)

        for path in ADAPTERS:
            with self.subTest(adapter=path.name):
                source = path.read_text(encoding="utf-8")
                self.assertIn("Lens::windowDisposition", source)
                self.assertIn("Event::bus()->m_events.window.fullscreen.listen", source)

                scale_for = function_body(source, "float scaleFor(")
                self.assertIn("isOrdinaryTiled", scale_for)

                timer = function_body(source, "void onAnimationTimer(")
                self.assertIn("FullscreenSuspended", timer)
                self.assertIn("Lens::suspendWindow", timer)
                self.assertIn("Ineligible", timer)
                self.assertIn("g_windows.erase(it)", timer)

                configure_name = (
                    "void hookSendWindowSize(" if "lens_native" in path.name else "void hookTargetSendWindowSize("
                )
                configure = function_body(source, configure_name)
                self.assertIn("FullscreenSuspended", configure)
                self.assertIn("Lens::suspendWindow", configure)
                self.assertIn("Ineligible", configure)
                self.assertIn("Lens::resumeWindow", configure)
                full_screen_branch = configure.index("FullscreenSuspended")
                stock_configure = configure.index("original", full_screen_branch)
                erase = configure.find("g_windows.erase", full_screen_branch)
                self.assertTrue(erase < 0 or erase > stock_configure,
                                "fullscreen configure must remain enrolled while stock configure runs")

                init = function_body(source, "PLUGIN_INIT(HANDLE handle)")
                self.assertIn("g_fullscreenListener", init)
                self.assertIn("ensureAnimationTimer", init)
                exit_body = function_body(source, "void PLUGIN_EXIT()")
                self.assertIn("g_fullscreenListener = {}", exit_body)


if __name__ == "__main__":
    unittest.main(verbosity=2)
