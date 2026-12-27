# langcaret

A macOS-style keyboard language banner for Hyprland: switch layouts and `HE` / `EN` appears under the text caret,
then fades. A small standalone daemon (not a Hyprland plugin), themed with the Shizuku palette from the dotfiles.

## Install

```sh
make test
make install   # ~/.local/bin/langcaret
```

Needs `wayland`, `wayland-protocols`, `pango` and `cairo`. Start it with Hyprland:

```lua
hl.exec_cmd(os.getenv("HOME") .. "/.local/bin/langcaret")   -- inside hl.on("hyprland.start", ...)
```

## How it works

- Listens for `activelayout` on Hyprland's event socket, so your existing layout shortcut is unchanged.
- Registers as a Wayland input method only to place a popup at the caret. It never grabs the keyboard.
- With no focused text field (empty workspace, XWayland window) the banner appears by the mouse pointer.
- Only one input method can run at a time, so it cannot run alongside fcitx5 or ibus.

Tested with kitty and Chrome 159 (no flags; `--wayland-text-input-version=3` misplaced the banner).

Size, timing, font and colours are constants at the top of `langcaret.c`; edit and `make install`.
