# hyprland-scroll-proportional-resize

A Hyprland plugin for the scrolling layout: resizing a window with the mouse moves the line
between two windows, within the current view.

- **One axis per border.** A drag on a window border resizes along that border's axis only. The
  edge comes from the hover cursor Hyprland already shows, so hover cursor and drag always agree.
  Without the plugin, Hyprland starts every border drag as a corner drag (picked by the quarter of
  the window that was clicked), and the scrolling layout applies the horizontal mouse movement to
  the column width even on a top or bottom border.
- **Widths are traded between neighbouring columns.** Dragging the line between two columns
  makes one wider and the other narrower by the same amount, so the line moves and the columns
  around it stay put. Heights within a column are already traded by Hyprland. This only happens
  between two columns that are both fully on screen; at the screen edges the width does not
  change, and border presses on windows not fully on screen are ignored.
- **Symmetric cursors.** Border cursors are the double arrows (`ns-resize`, `ew-resize`,
  `nwse-resize`, `nesw-resize`), since the line is resized, not one window.

Keyboard resizes and `Mod` + right-drag are unchanged, apart from the width trading.

## Requirements

- Hyprland 0.57 with the scrolling layout
- `general.resize_on_border = true` for border drags

The plugin has no options.

## Install

```
hyprpm add https://github.com/Garbaz/hyprland-scroll-proportional-resize
hyprpm enable scroll-proportional-resize
hyprpm reload
```

After a Hyprland update, `hyprpm update` rebuilds it.

## Build by hand

```
make
hyprctl plugin load "$PWD/scroll-proportional-resize.so"
```
