from pathlib import Path
import unittest


SERVICE = Path(__file__).resolve().parents[1] / "ui" / "Service.qml"
SOURCE = SERVICE.read_text(encoding="utf-8")


class ServiceNotificationContractTests(unittest.TestCase):
    def test_notification_uses_argv_and_deduplicates_per_start(self):
        notify = SOURCE.split("function notifyFailure(detail) {", 1)[1].split(
            "function failBeforeStart(message) {", 1
        )[0]
        self.assertIn("if (failureNotified) return", notify)
        self.assertIn("failureNotified = true", notify)
        self.assertIn("Quickshell.execDetached([", notify)
        self.assertIn('"notify-send"', notify)
        self.assertIn('"Omarchy Lens failed to start"', notify)
        self.assertNotIn('"sh", "-c"', notify)

    def test_startup_preflight_failures_notify(self):
        start = SOURCE.split("function startSupervisor() {", 1)[1].split(
            "function receiveStatus(line) {", 1
        )[0]
        self.assertEqual(start.count("failBeforeStart("), 2)
        self.assertIn("Could not resolve the installed plugin directory", start)
        self.assertIn("Could not create a safe Lens session token", start)

    def test_stderr_is_recorded_but_only_nonzero_exit_is_a_failure(self):
        receive = SOURCE.split("function receiveIssue(line) {", 1)[1].split(
            "function requestStatus() {", 1
        )[0]
        self.assertIn("lastIssue = value", receive)
        self.assertIn('value.indexOf("Lens: ") === 0', receive)
        self.assertNotIn('lensState = "error"', receive)
        self.assertNotIn("notifyFailure(", receive)

        process_exit = SOURCE.split("onExited: function(exitCode) {", 1)[1].split(
            "\n    }\n  }\n\n  ShellIpc", 1
        )[0]
        self.assertIn('exitCode !== 0 && root.lensState !== "stopping"', process_exit)
        self.assertIn("root.notifyFailure(detail)", process_exit)
        self.assertIn('root.lensState = "stopped"', process_exit)

    def test_status_ipc_keeps_the_issue_field(self):
        status = SOURCE.split("function requestStatus() {", 1)[1].split(
            "Component.onCompleted", 1
        )[0]
        self.assertIn("issue: lastIssue", status)


if __name__ == "__main__":
    unittest.main()
