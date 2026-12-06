import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class QmlRuntimeTest(unittest.TestCase):
    def run_service(self, mode):
        with tempfile.TemporaryDirectory(prefix="lens-qml-") as temp:
            root = Path(temp)
            (root / "ui").mkdir()
            service_src = Path(__file__).resolve().parent.parent / "ui" / "Service.qml"
            shutil.copy2(service_src, root / "ui" / "Service.qml")

            helpers = root / "helpers"
            helpers.mkdir()
            supervisor = helpers / "supervisor.sh"
            supervisor.write_text(
                "#!/bin/sh\n"
                'if [ "$1" = "--stop" ]; then exit 0; fi\n'
                'if [ "$LENS_HELPER_MODE" = "failure" ]; then\n'
                "  printf '%s\\n' 'Lens: helpful fixture error' >&2\n"
                "  exit 1\n"
                "fi\n"
                "printf '%s\\n' 'compile warning' >&2\n"
                "printf '%s\\n' 'STATUS active'\n"
                "while IFS= read -r line; do\n"
                '  [ "$line" = "--stop" ] && exit 0\n'
                "done\n"
                "exit 0\n"
            )
            supervisor.chmod(0o755)

            fake_bin = root / "bin"
            fake_bin.mkdir()
            notice_log = root / "notice-argv.jsonl"
            notify_send = fake_bin / "notify-send"
            notify_send.write_text(
                "#!/usr/bin/env python3\n"
                "import json, os, sys\n"
                "with open(os.environ['LENS_NOTICE_LOG'], 'a', encoding='utf-8') as f:\n"
                "    f.write(json.dumps(sys.argv[1:]) + '\\n')\n"
            )
            notify_send.chmod(0o755)

            stock_shell = Path("/usr/share/omarchy/shell")
            for module in ("Commons", "Ui"):
                target = stock_shell / module
                link = root / module
                if target.exists() and not link.exists():
                    link.symlink_to(target, target_is_directory=True)

            (root / "shell.qml").write_text(
                'import QtQuick; import Quickshell; import "ui" as Lens; ShellRoot { Lens.Service { id: svc } '
                "Timer { interval: 1800; running: true; onTriggered: { "
                "console.log('RESULT', svc.lensState, svc.lastIssue); Qt.quit() } } }\n"
            )

            private = root / "private"
            env_dirs = {}
            for name in ("home", "config", "cache", "runtime"):
                path = private / name
                path.mkdir(parents=True, exist_ok=True)
                env_dirs[name] = path
            env_dirs["runtime"].chmod(0o700)

            env = os.environ.copy()
            env.update(
                {
                    "HOME": str(env_dirs["home"]),
                    "XDG_CONFIG_HOME": str(env_dirs["config"]),
                    "XDG_CACHE_HOME": str(env_dirs["cache"]),
                    "XDG_RUNTIME_DIR": str(env_dirs["runtime"]),
                    "QT_QPA_PLATFORM": "offscreen",
                    "QT_QUICK_BACKEND": "software",
                    "PATH": str(fake_bin) + os.pathsep + env.get("PATH", ""),
                    "LENS_NOTICE_LOG": str(notice_log),
                    "LENS_HELPER_MODE": mode,
                }
            )
            for name in (
                "DISPLAY",
                "WAYLAND_DISPLAY",
                "DBUS_SESSION_BUS_ADDRESS",
                "QT_QPA_PLATFORMTHEME",
            ):
                env.pop(name, None)

            command = ["/usr/bin/qs", "--no-color", "-p", str(root)]
            try:
                result = subprocess.run(
                    command,
                    cwd=root,
                    env=env,
                    text=True,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    timeout=12,
                    check=False,
                )
            except (OSError, subprocess.TimeoutExpired) as exc:
                stdout = getattr(exc, "stdout", "") or ""
                stderr = getattr(exc, "stderr", "") or ""
                self.fail(
                    f"mode={mode}: {command!r} failed: {type(exc).__name__}: {exc}"
                    f"\nexit=unavailable\nstdout:\n{stdout}\nstderr:\n{stderr}"
                )

            records = []
            if notice_log.exists():
                records = [json.loads(line) for line in notice_log.read_text().splitlines()]
            return result, records

    def assert_qml_started(self, result, mode, expected_state):
        detail = (
            f"mode={mode}; exit={result.returncode}"
            f"\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}"
        )
        self.assertEqual(result.returncode, 0, detail)
        result_lines = [line for line in result.stdout.splitlines() if "RESULT" in line]
        self.assertTrue(result_lines, detail)
        self.assertTrue(
            any("RESULT" in line and expected_state in line.lower() for line in result_lines),
            detail,
        )

    def test_failure_reports_issue_and_notifies_once(self):
        result, records = self.run_service("failure")
        self.assert_qml_started(result, "failure", "error")
        self.assertEqual(
            sum("helpful fixture error" in json.dumps(record) for record in records),
            1,
            f"notification argv records={records!r}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}",
        )

    def test_healthy_status_suppresses_notification_through_shutdown(self):
        result, records = self.run_service("healthy")
        self.assert_qml_started(result, "healthy", "active")
        self.assertEqual(
            records,
            [],
            f"expected no notifications after shutdown; records={records!r}"
            f"\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}",
        )


if __name__ == "__main__":
    unittest.main()
