import QtQuick
import qs.Commons as Commons
import qs.Ui as Ui

Ui.BarWidget {
  id: root
  moduleName: "io.github.dumpsteredition.omarchy-lens"

  // The shell resolves this by plugin id; guard both intermediate objects so
  // a missing/disabled service never leaves a dead bar target behind.
  readonly property var lensService: bar && bar.shell && typeof bar.shell.serviceFor === "function"
    ? bar.shell.serviceFor("io.github.dumpsteredition.omarchy-lens") : null
  readonly property bool serviceAvailable: lensService !== null && lensService !== undefined
  readonly property bool desiredEnabled: serviceAvailable && lensService.desiredEnabled === true
  readonly property bool busy: serviceAvailable && lensService.busy === true
  readonly property bool failed: serviceAvailable && lensService.lensState === "error"
  readonly property bool running: serviceAvailable && lensService.lensState === "active"

  visible: serviceAvailable
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  Commons.Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  Ui.BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: root.running || tooltipHovered || activeFocus ? "\u{F02F1}" : ""
    tooltipText: strings.t(root.desiredEnabled && !root.failed ? "lens.tooltip.off" : "lens.tooltip.on")
    keepSpace: true
    interactive: root.serviceAvailable
    maintainIndicatorReveal: true
    revealHost: root.bar
    active: root.running
    useActiveColor: false
    dimmed: !root.running
    pressFeedbackButtons: Qt.LeftButton
    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: strings.t("lens.accessible.name")
    Accessible.description: root.failed
      ? strings.t("lens.accessible.error")
      : root.busy
        ? strings.t(root.desiredEnabled ? "lens.accessible.starting" : "lens.accessible.stopping")
        : strings.t(root.running ? "lens.accessible.active" : "lens.accessible.off")

    onPressed: function(mouseButton) {
      if (mouseButton !== Qt.LeftButton || !root.serviceAvailable) return
      if (root.failed && root.desiredEnabled) root.lensService.retry()
      else root.lensService.toggle()
    }

    Keys.onPressed: function(event) {
      if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space)
          && root.serviceAvailable) {
        if (root.failed && root.desiredEnabled) root.lensService.retry()
        else root.lensService.toggle()
        event.accepted = true
      }
    }

    Rectangle {
      anchors.fill: parent
      visible: button.activeFocus
      color: "transparent"
      border.color: button.activeColor
      border.width: 1
      radius: 2
      z: 2
    }
  }
}
