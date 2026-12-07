"""Focused partial-damage policy and ABI wiring regression."""
from __future__ import annotations

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest

PRODUCT = Path(__file__).resolve().parents[1]
REGRESSION = PRODUCT / "tests" / "test_native_scaled_damage.cpp"
ADAPTER_056 = PRODUCT / "native" / "lens_native.cpp"
ADAPTER_057 = PRODUCT / "native" / "lens_057.cpp"
ADAPTERS = (("0.56.2", ADAPTER_056), ("0.57.2", ADAPTER_057))
DAMAGE_SYMBOL = "_ZN6Render13IHyprRenderer13damageSurfaceEN9Hyprutils6Memory14CSharedPointerI18CWLSurfaceResourceEEddd"
DAMAGE_SIGNATURE = (
    "Render::IHyprRenderer::damageSurface("
    "Hyprutils::Memory::CSharedPointer<CWLSurfaceResource>, double, double, double)"
)


def without_comments(source: str) -> str:
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.DOTALL)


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


class NativeScaledDamageTests(unittest.TestCase):
    def compile_and_run(self, flags: list[str]) -> subprocess.CompletedProcess[str]:
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        with tempfile.TemporaryDirectory(prefix="lens-scaled-damage-") as temp:
            executable = Path(temp) / "scaled-damage-regression"
            build = subprocess.run(
                compiler
                + ["-std=c++23", "-Wall", "-Wextra", "-Werror", *flags, str(REGRESSION), "-o", str(executable)],
                text=True,
                capture_output=True,
                check=False,
                timeout=60,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            return subprocess.run([str(executable)], text=True, capture_output=True, check=False, timeout=10)

    def test_pre_fix_incremental_only_path_is_red(self):
        result = self.compile_and_run(["-DLENS_TEST_OLD_POLICY"])
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("pre-fix tile clip loses visible x=620,y=670 client damage", result.stderr)

    def test_candidate_scaled_damage_policy_is_green_and_quiet_outside_scope(self):
        result = self.compile_and_run([])
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("candidate/green scaled-surface damage regression passed (outside-tile 581x625 case)", result.stdout)

    def test_both_pinned_adapters_install_and_remove_the_owner_scoped_hook(self):
        for version, path in ADAPTERS:
            with self.subTest(version=version):
                source = without_comments(path.read_text(encoding="utf-8"))
                self.assertIn(DAMAGE_SYMBOL, source)
                self.assertIn(DAMAGE_SIGNATURE, source)
                self.assertIn("g_damageSurfaceHook = nullptr", source)
                self.assertIn("g_damageSurfaceHook", function_body(source, "void removeInstalledHooks("))

                damage = function_body(source, "void hookDamageSurface(")
                self.assertIn("originalDamageSurface()(renderer, surface, x, y, scale)", damage)
                self.assertIn("Lens::shouldForceFullWindowDamage", damage)
                self.assertIn("ownerScale < Lens::MAX_SCALE && hasNonEmptySurfaceDamage(surface)", damage)
                self.assertIn("g_pHyprRenderer->damageWindow(owner, true)", damage)
                self.assertLess(damage.index("originalDamageSurface()("), damage.index("damageWindow(owner, true)"))

                owner = function_body(source, "PHLWINDOW damageOwnerForSurface(")
                self.assertIn("SURFACE_ROLE_SUBSURFACE", owner)
                self.assertIn("t1Parent()", owner)
                self.assertIn("CPopup::fromView", owner)

    def test_056_popup_owner_resolution_uses_only_the_pinned_4_5_api(self):
        source = without_comments(ADAPTER_056.read_text(encoding="utf-8"))
        owner = function_body(source, "PHLWINDOW damageOwnerForSurface(")
        self.assertIn("popup->getT1Owner()", owner)
        self.assertIn("const auto ownerView = t1Owner->view()", owner)
        self.assertIn("Window::fromView(ownerView)", owner)
        self.assertIn("if (!t1Owner)", owner)
        self.assertIn("if (!ownerView)", owner)
        self.assertIn("if (!ownerWindow)", owner)
        self.assertNotIn("windowOwner()", owner)

    def test_057_popup_owner_resolution_keeps_its_distinct_pinned_api(self):
        source = without_comments(ADAPTER_057.read_text(encoding="utf-8"))
        owner = function_body(source, "PHLWINDOW damageOwnerForSurface(")
        self.assertIn("return popup->windowOwner()", owner)
        self.assertNotIn("getT1Owner()", owner)

    def test_056_damage_gate_reads_valid_pending_regions_without_newer_compute_damage_api(self):
        source = without_comments(ADAPTER_056.read_text(encoding="utf-8"))
        probe = function_body(source, "bool hasNonEmptySurfaceDamage(")
        self.assertIn("current.texture", probe)
        self.assertIn("current.size.x <= 0.0", probe)
        self.assertIn("current.size.y <= 0.0", probe)
        self.assertIn("current.bufferSize.x <= 0.0", probe)
        self.assertIn("current.bufferSize.y <= 0.0", probe)
        self.assertIn("!current.damage.empty() || !current.bufferDamage.empty()", probe)
        self.assertNotIn("wlSurface->computeDamage(", probe)
        self.assertNotIn("std::nullopt", source)
        self.assertNotIn("SurfaceDamageRestore", source)

    def test_057_damage_gate_keeps_its_exact_region_probe_and_restores_pending_damage(self):
        source = without_comments(ADAPTER_057.read_text(encoding="utf-8"))
        probe = function_body(source, "bool hasNonEmptySurfaceDamage(")
        self.assertIn("computeDamage(std::nullopt)", probe)
        self.assertIn("correctSmallVec()", probe)
        self.assertIn("surface->m_current.size", probe)
        self.assertIn("damage.intersect(contentBounds)", probe)
        self.assertNotIn("wlSurface->getSurfaceBoxGlobal()", probe)
        self.assertIn("SurfaceDamageRestore restore(*surface)", probe)
        restore = function_body(source, "~SurfaceDamageRestore()")
        self.assertIn("m_current.damage", restore)
        self.assertIn("m_current.bufferDamage", restore)


if __name__ == "__main__":
    unittest.main(verbosity=2)
