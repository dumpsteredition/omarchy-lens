import QtCore as QtCore
import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons

// Omarchy creates this service only while Lens is enabled. One supervisor owns
// each native load and its per-session cleanup; the bar only changes intent.
Item {
  id: root

  property var shell: null
  property string lensState: "stopped"
  property string lastIssue: ""
  property string sessionToken: ""
  property string lastHelperIssue: ""
  property bool failureNotified: false
  property bool desiredEnabled: true
  property bool busy: false
  property bool preferencesLoaded: false
  property bool stopRequested: false
  property bool destroying: false

  readonly property url configFileUrl: QtCore.StandardPaths.writableLocation(QtCore.StandardPaths.ConfigLocation).toString() + "/omarchy-lens.ini"

  QtCore.Settings {
    id: lensSettings
    location: root.configFileUrl
    category: "Lens"
  }

  function notifyFailure(detail) {
    if (failureNotified) return
    failureNotified = true
    var message = String(detail || "").trim()
    if (!message) message = "The Lens supervisor stopped unexpectedly."
    if (message.indexOf("Lens: ") === 0) message = message.slice(6)
    if (message.toLowerCase().indexOf("retry lens") < 0) {
      message += "\nFix the reported issue, then retry Lens."
    }
    Quickshell.execDetached([
      "notify-send",
      "--app-name=Omarchy Lens",
      "--urgency=normal",
      "--expire-time=10000",
      "Omarchy Lens failed to start",
      message
    ])
  }

  function failBeforeStart(message) {
    lensState = "error"
    busy = false
    lastIssue = message
    console.warn("Lens: " + message)
    notifyFailure(message)
  }

  function helperPath() {
    var url = String(Qt.resolvedUrl("../helpers/supervisor.sh"))
    if (url.indexOf("file://") !== 0) return ""
    try {
      // Keep this as an argv path (never a shell command); decoding preserves
      // plugin directories containing spaces, #, or other URL-escaped bytes.
      return decodeURIComponent(url.slice("file://".length))
    } catch (error) {
      return ""
    }
  }

  function randomHexChunk() {
    var value = Math.floor(Math.random() * 0x100000000)
    var hex = value.toString(16)
    while (hex.length < 8) hex = "0" + hex
    return hex
  }

  function createSessionToken() {
    return randomHexChunk() + randomHexChunk() + randomHexChunk() + randomHexChunk()
  }

  function startSupervisor() {
    if (destroying || !preferencesLoaded || !desiredEnabled || supervisor.running) return
    busy = true
    lensState = "starting"
    lastIssue = ""
    lastHelperIssue = ""
    failureNotified = false
    var path = helperPath()
    if (!path) {
      failBeforeStart("Could not resolve the installed plugin directory from Service.qml.")
      return
    }
    sessionToken = createSessionToken()
    if (!/^[0-9a-f]{32}$/.test(sessionToken)) {
      failBeforeStart("Could not create a safe Lens session token.")
      return
    }
    supervisor.command = ["bash", path, "--session", sessionToken]
    supervisor.running = true
  }

  function requestSupervisorStop() {
    if (!supervisor.running) {
      busy = false
      if (lensState !== "error") lensState = "stopped"
      return
    }
    if (stopRequested) return
    stopRequested = true
    busy = true
    lensState = "stopping"
    // The helper serializes this request with ownership cleanup. Wait for its
    // exit (including unload completion) before honoring a queued restart.
    supervisor.write("stop\n")
  }

  function setEnabled(enabled) {
    var next = Boolean(enabled)
    var changed = next !== desiredEnabled
    desiredEnabled = next
    if (changed) {
      lensSettings.setValue("enabled", next)
      lensSettings.sync()
    }
    if (!preferencesLoaded) return statusSnapshot()
    if (next) {
      if (!supervisor.running && !busy) startSupervisor()
      // If a stop is already in flight, onExited starts the latest desired
      // state after the previous helper has completed its owned cleanup.
    } else {
      requestSupervisorStop()
    }
    return statusSnapshot()
  }

  function toggle() {
    return setEnabled(!desiredEnabled)
  }

  function retry() {
    if (!preferencesLoaded || !desiredEnabled || supervisor.running || busy) return statusSnapshot()
    startSupervisor()
    return statusSnapshot()
  }

  function statusSnapshot() {
    return JSON.stringify({
      id: "io.github.dumpsteredition.omarchy-lens",
      state: lensState,
      issue: lastIssue,
      desiredEnabled: desiredEnabled,
      busy: busy
    })
  }

  function receiveStatus(line) {
    var value = String(line || "").trim()
    if (value.indexOf("STATUS ") === 0) {
      var nextState = value.slice(7)
      lensState = stopRequested && nextState === "active" ? "stopping" : nextState
      if (!stopRequested && nextState !== "starting") busy = false
    } else if (value) {
      console.warn("Lens service: " + value)
    }
  }

  function receiveIssue(line) {
    var value = String(line || "").trim()
    if (!value) return
    lastIssue = value
    if (value.indexOf("Lens: ") === 0) lastHelperIssue = value.slice(6)
    console.warn(value)
  }

  function requestStatus() {
    if (supervisor.running && !stopRequested) supervisor.write("status\n")
    // Keep the established IPC status fields and meanings unchanged.
    return JSON.stringify({ id: "io.github.dumpsteredition.omarchy-lens", state: lensState, issue: lastIssue })
  }

  Component.onCompleted: {
    desiredEnabled = String(lensSettings.value("enabled", true)).toLowerCase() === "true"
    preferencesLoaded = true
    if (desiredEnabled) startSupervisor()
    else lensState = "stopped"
  }

  Component.onDestruction: {
    destroying = true
    // Preserve Omarchy's full plugin-disable path. The detached helper can
    // recover only this service token's owned module; it never disables Lens.
    lensState = "stopping"
    busy = true
    var path = helperPath()
    if (path && sessionToken) {
      Quickshell.execDetached(["bash", path, "--stop", sessionToken])
    }
    if (supervisor.running) {
      supervisor.write("stop\n")
      supervisor.running = false
    }
  }

  Process {
    id: supervisor
    stdinEnabled: true
    stdout: SplitParser {
      onRead: function(line) { root.receiveStatus(line) }
    }
    stderr: SplitParser {
      onRead: function(line) { root.receiveIssue(line) }
    }
    onExited: function(exitCode) {
      var restartAfterCleanup = root.stopRequested && root.desiredEnabled && !root.destroying
      root.stopRequested = false
      root.busy = false
      if (exitCode !== 0 && root.lensState !== "stopping") {
        root.lensState = "error"
        var detail = root.lastHelperIssue
        if (!detail) {
          detail = "Lens supervisor exited with code " + exitCode + " without a final helper diagnostic. Check the Omarchy Lens service status/log."
          if (root.lastIssue) root.lastIssue += "\n" + detail
          else root.lastIssue = detail
        }
        console.warn("Lens: supervisor exited with code " + exitCode + "; no retry was started.")
        root.notifyFailure(detail)
      } else if (root.lensState !== "error") {
        root.lensState = "stopped"
      }
      if (restartAfterCleanup && root.desiredEnabled && !root.destroying) root.startSupervisor()
    }
  }

  ShellIpc {
    target: "lens"

    function status(): string {
      return root.requestStatus()
    }

    function refresh(): string {
      root.requestStatus()
      return "status requested from the scoped Hyprland instance"
    }

    function toggle(): string {
      return root.toggle()
    }

    function setEnabled(enabled: bool): string {
      return root.setEnabled(enabled)
    }

    function retry(): string {
      return root.retry()
    }
  }
}
