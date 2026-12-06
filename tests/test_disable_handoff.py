#!/usr/bin/env python3
"""Isolated disable-cleanup tests; Hyprland and jq are deliberately mocked."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

PRODUCT = Path(__file__).resolve().parents[1]
SERVICE = PRODUCT / "ui" / "Service.qml"
HELPER = PRODUCT / "helpers" / "supervisor.sh"
ABI = "efb50993780079460b0cbed1363e2166a2de1d9f"
OLD_TOKEN = "1" * 32
NEW_TOKEN = "2" * 32

HYPRCTL = r'''#!{python}
import json, os, sys
from pathlib import Path
args = sys.argv[1:]
if args[:2] != ["--instance", os.environ["HYPRLAND_INSTANCE_SIGNATURE"]]:
    print("wrong compositor instance", file=sys.stderr)
    sys.exit(2)
args = args[2:]
loaded_file = Path(os.environ["LENS_TEST_LOADED"])
if args == ["version"]:
    print("Hyprland 0.56.2 built from branch v0.56.2 at commit {abi} (dirty)")
elif args == ["-j", "plugin", "list"]:
    loaded = loaded_file.read_text().strip()
    print(json.dumps([{{"name": "omarchy-lens"}}] if loaded else []))
elif len(args) == 3 and args[:2] == ["plugin", "unload"]:
    target = args[2]
    with open(os.environ["LENS_TEST_UNLOAD_LOG"], "a", encoding="utf-8") as log:
        log.write(target + "\n")
    if loaded_file.read_text().strip() == target:
        loaded_file.write_text("")
        print("ok")
    else:
        print("plugin not loaded", file=sys.stderr)
        sys.exit(1)
else:
    print("unexpected hyprctl request: " + repr(args), file=sys.stderr)
    sys.exit(2)
'''

JQ = r'''#!{python}
import json, sys
args = sys.argv[1:]
value = json.load(sys.stdin)
if "-e" in args:
    sys.exit(0 if args[-1] == 'type == "array"' and isinstance(value, list) else 1)
if "--arg" in args:
    index = args.index("--arg")
    name = args[index + 2]
    print(sum(1 for item in value if item.get("name") == name))
    sys.exit(0)
print("unsupported jq invocation", file=sys.stderr)
sys.exit(2)
'''


class DisableHandoffTests(unittest.TestCase):
    def make_case(self, base: Path, marker_token: str | None, loaded_path: str):
        home = base / "home"
        cache_home = home / ".cache"
        lens_cache = cache_home / "omarchy-lens"
        state_dir = lens_cache / "sessions" / "disable-test-instance"
        module = lens_cache / "modules" / ABI / ("lens-" + "a" * 64 + ".so")
        state_dir.mkdir(parents=True)
        module.parent.mkdir(parents=True)
        marker = state_dir / "owned-module"
        state = [ABI, str(module)]
        if marker_token is not None:
            state.append(marker_token)
        marker.write_text("\n".join(state) + "\n", encoding="utf-8")

        fake_bin = base / "bin"
        fake_bin.mkdir()
        for name, template in (("hyprctl", HYPRCTL), ("jq", JQ)):
            path = fake_bin / name
            path.write_text(template.format(python=sys.executable, abi=ABI), encoding="utf-8")
            path.chmod(0o755)

        loaded_file = base / "loaded-path"
        loaded_file.write_text(loaded_path, encoding="utf-8")
        unload_log = base / "unloads"
        env = os.environ.copy()
        env.update(
            HOME=str(home),
            XDG_CACHE_HOME=str(cache_home),
            HYPRLAND_INSTANCE_SIGNATURE="disable-test-instance",
            LENS_TEST_LOADED=str(loaded_file),
            LENS_TEST_UNLOAD_LOG=str(unload_log),
            PATH=str(fake_bin) + os.pathsep + env["PATH"],
        )
        return module, marker, loaded_file, unload_log, env

    def run_stop(self, env: dict[str, str], token: str):
        return subprocess.run(
            ["bash", str(HELPER), "--stop", token],
            env=env,
            text=True,
            capture_output=True,
            check=False,
            timeout=10,
        )

    def test_detached_cleanup_unloads_only_the_owned_module(self):
        with tempfile.TemporaryDirectory() as directory:
            module, marker, loaded, unload_log, env = self.make_case(
                Path(directory), OLD_TOKEN, ""
            )
            loaded.write_text(str(module), encoding="utf-8")

            result = self.run_stop(env, OLD_TOKEN)

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(loaded.read_text(), "")
            self.assertEqual(unload_log.read_text().splitlines(), [str(module)])
            self.assertFalse(marker.exists())
            self.assertIn("STATUS inactive", result.stdout)

    def test_stale_disable_does_not_unload_a_reenabled_session(self):
        with tempfile.TemporaryDirectory() as directory:
            module, marker, loaded, unload_log, env = self.make_case(
                Path(directory), NEW_TOKEN, ""
            )
            loaded.write_text(str(module), encoding="utf-8")

            result = self.run_stop(env, OLD_TOKEN)

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(loaded.read_text(), str(module))
            self.assertFalse(unload_log.exists())
            self.assertTrue(marker.exists())
            self.assertIn("STATUS superseded", result.stdout)

    def test_foreign_same_name_module_is_not_unloaded(self):
        with tempfile.TemporaryDirectory() as directory:
            module, marker, loaded, unload_log, env = self.make_case(
                Path(directory), OLD_TOKEN, ""
            )
            foreign_module = str(Path(directory) / "not-lens-owned.so")
            loaded.write_text(foreign_module, encoding="utf-8")

            result = self.run_stop(env, OLD_TOKEN)

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(loaded.read_text(), foreign_module)
            self.assertEqual(unload_log.read_text().splitlines(), [str(module)])
            self.assertFalse(marker.exists())
            self.assertIn("STATUS conflict", result.stdout)

    def test_legacy_two_line_marker_remains_cleanable(self):
        with tempfile.TemporaryDirectory() as directory:
            module, marker, loaded, unload_log, env = self.make_case(
                Path(directory), None, ""
            )
            loaded.write_text(str(module), encoding="utf-8")

            result = self.run_stop(env, OLD_TOKEN)

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(loaded.read_text(), "")
            self.assertEqual(unload_log.read_text().splitlines(), [str(module)])
            self.assertFalse(marker.exists())

    def test_service_starts_detached_cleanup_and_keeps_tokens_in_the_argv(self):
        source = SERVICE.read_text(encoding="utf-8")
        self.assertIn('["bash", path, "--session", sessionToken]', source)
        self.assertIn(
            'Quickshell.execDetached(["bash", path, "--stop", sessionToken])', source
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
