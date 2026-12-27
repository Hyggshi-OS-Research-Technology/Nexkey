# Direct typing with `nexkey-uinput-server`

Direct typing (no underline) writes characters straight into the document. Adding a
tone mark to a letter that is already there means deleting it and writing a new one.
Applications handle that differently: Chromium, Electron, terminals and many Wayland
clients ignore `deleteSurroundingText`, and forwarded BackSpace events can arrive in a
different order than the commit that follows them. The visible result is garbled text.

`nexkey-uinput-server` is available as an explicit per-application rule for
clients that need physical BackSpace events. NexKey does not enable it globally:
the virtual-device event queue can still be reordered by a Wayland compositor.

## How it works

1. The addon needs to replace `n` characters. It sends one request to the server.
2. The server presses BackSpace `n` times through a virtual keyboard (`/dev/uinput`),
   a few milliseconds apart, and ends with an anchor key (Pause).
3. The addon receives every BackSpace and the anchor as ordinary key events. The
   BackSpaces are passed on, so the application really deletes the characters. The
   anchor is swallowed.
4. Only when the anchor arrives does the addon commit the new text. Keys the user
   types in the meantime wait in a queue (at most 50) and are replayed afterwards.
5. If the anchor never arrives, a 250 ms timer ends the replacement, so typing cannot
   stay blocked.

```
engine: "a" -> "á"   addon -> server: Backspace x1
server:  BackSpace, ANCHOR        (real key events)
addon:   echo BackSpace (pass) -> ANCHOR (swallow) -> commit "á" -> replay queued keys
```

## Install

Build with `libevdev` development files (`libevdev-dev`, `libevdev-devel`), then:

```sh
sudo systemctl enable --now nexkey-uinput-server@$USER.service
fcitx5 -r -d
```

The unit loads the `uinput` module through `modules-load.d`, runs with almost every
capability removed and accepts a connection only from the `fcitx5` process of the user
it was started for (`SO_PEERCRED` plus the executable name).

## Behaviour

| Situation | Result |
|---|---|
| Direct typing on, application supports surrounding text | Fcitx direct typing |
| Direct typing on, no surrounding text | preedit, to preserve edits correctly |
| `app=uinput`, server not running | that application falls back to preedit |
| `app=preedit` | preedit, always |

The diagnostics page shows `uinput` as the mode when it is used.

## Tuning

`app=uinput:INTERVAL:POST` with both values in milliseconds. The defaults are 5 and 0.
Raise `INTERVAL` when an application drops BackSpaces, raise `POST` when the new text
lands before the deletions are applied.

## Limits

- A BackSpace pressed by hand during a replacement is counted as one of ours.
- The server needs a working `/dev/uinput`. Containers and some sandboxes do not
  provide it.
- On Wayland the virtual keyboard is a normal input device, so the compositor must be
  allowed to use it. Fcitx5 sees the keys the same way as on X11.

## Testing without a keyboard

`nexkey-uinput-server --dry-run` prints the taps instead of injecting them and skips
the executable check, so the protocol can be tried from a script. The unit tests cover
the wire format and the pacing.
