# Lens for Omarchy

**More room in the same tile.**

Ever drag a divider just to reach a button, click it, then drag the divider right back? That’s why Lens exists.

Open your usual windows, then turn Lens on. The apps in narrow tiles scale down right where they are. Your dividers stay put, your monitor scale stays put, and you don’t have to reopen anything. New tiled windows join automatically.

![Six tiles in the same layout. Watch the answer box in the bottom-right chat window.](docs/media/lens-toggle.gif)

Watch the bottom-right tile. There’s room for “What should we build?” in both layouts. In the second one, there’s also room to answer.

## Try it

1. **Start with Lens off.** Open a few windows side by side, then turn it on. Watch the windows you already have open: if a tile is tight, you’ll see more of the app without touching the divider.
2. **Drag a divider.** When there’s enough room, Lens leaves the app at 100%. A 581 × 625 tile sits at about 90%; tighter tiles can go down to 75%. Both width and height count. Text and click targets get smaller too.
3. **Flip it back off.** Those same windows return to normal scale inside the same tiles. Floating windows are left alone. A tiled app in fullscreen stays at 100% and picks up Lens when it returns to its tile.

![The same six-tile desk, with callouts showing where controls and content get clipped.](docs/media/lens-clutter-cleanup.gif)

## Install

Lens is an Omarchy shell plugin with a native Hyprland module. It works with ordinary tiled **Wayland and XWayland** windows, whether they’re already open or launched later. No special launcher is needed.

Copy this repository’s HTTPS URL from **Code → HTTPS**. In Omarchy, open **Setup → Plugins → Add Plugin**, paste the URL, then enable Lens. On 4.6 you can also run this in a terminal and paste the URL when prompted:

```sh
omarchy plugin add --enable
```

On first enable, Lens builds the module locally. You’ll need a C++23 compiler (`c++`), `make`, `pkg-config`, and Hyprland development headers matching the running build. Lens doesn’t install packages for you. If startup fails, check the desktop notification or the shell logs.

**Optional: put the viewfinder beside the coffee cup.**

```sh
omarchy bar put io.github.dumpsteredition.omarchy-lens --after omarchy.indicators
```

Click the viewfinder to turn Lens off or on without removing the plugin. When it’s off, hover over its spot to bring the icon back. Lens remembers your choice.

## Compatibility · community preview

Lens selects its adapter using the **running Hyprland version and build commit**, not just the Omarchy version. If they don’t match a pair below, Lens won’t load. After a Hyprland update you may need a matching Lens release.

- **Omarchy 4.6.0** — Hyprland `0.57.2`, commit `11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947`. On a daily-use laptop, the viewfinder adjusted windows that were already open, and Discord’s hover controls cleared correctly. The redraw fix also passed a test for letters that previously stayed invisible while typing.
- **Omarchy 4.5.0** — Hyprland `0.56.2`, commit `efb50993780079460b0cbed1363e2166a2de1d9f`. On the stock 4.5 test desktop, three open terminals all gained rows and columns on enable. Turning Lens off restored each grid; turning it on again gave the same result without moving the tiles.

## Manage Lens

- Check status: `omarchy-shell lens status`
- Update from the repository: `omarchy plugin update io.github.dumpsteredition.omarchy-lens`
- Disable the plugin: `omarchy plugin disable io.github.dumpsteredition.omarchy-lens`
- Enable it again: `omarchy plugin enable io.github.dumpsteredition.omarchy-lens`
- Remove it: `omarchy plugin remove io.github.dumpsteredition.omarchy-lens`

## License

Lens is [MIT-licensed](LICENSE). The upstream [Hyprland BSD 3-Clause notice](licenses/Hyprland.txt) is included.
