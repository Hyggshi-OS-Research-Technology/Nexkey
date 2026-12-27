# NexKey 2.1.1 – Desktop Runtime Testing Checklist

Use this checklist to verify real-world typing behavior on Linux after unit tests pass (`ctest --test-dir build --output-on-failure`).

## 1. Automated Baseline

- [x] Core + CLI + Tests build cleanly.
- [x] `nexkey-tests`: 90/90 cases passed (including `test_stability.cpp`).
- [x] ASan + UBSan build (`/tmp/nexkey-asan`): 90/90 cases passed with zero sanitizer findings.

## 2. Core Typing Cases (verify in every target app)

- [ ] `tieengs` → `tiếng`
- [ ] `dduwowcj` → `được`, `truowngf` → `trường`, `nghieeng` → `nghiêng`
- [ ] `ass` → `as`, `miss` → `mis`
- [ ] Free diacritic removal:
  - `asz` → `a`, `aaz` → `a`, `aszz` → `az`
  - `dduwowngfz` → `đương` → `z` → `đưong` → `z` → `đuong` → `z` → `duong`
  - `tieengsz` → `tiêng` → `z` → `tieng`
- [ ] Backspace:
  - `gô` → Backspace → `g`
  - `gê` → Backspace → `g`
  - `tiếng` → Backspace repeatedly until empty (no duplicate/leftover characters)
  - Type diacritic → Backspace → retype a different diacritic (`as` → BS → `af` → BS → `ar`)
- [ ] VI/EN toggle mid-word (no dropped or duplicated letters, composition commits cleanly)
- [ ] Focus switch between two windows while composing (no preedit leaking into the second window)
- [ ] Rapid continuous typing (~100+ WPM burst) without reordered or lost characters

## 3. Input Method & Environment Matrix

| Frontend / Env | GTK3/GTK4 | Qt5/Qt6 | Electron (VS Code) | Chromium | Terminal |
| --- | --- | --- | --- | --- | --- |
| Fcitx5 (Wayland – GNOME) | [ ] | [ ] | [ ] | [ ] | [ ] |
| Fcitx5 (Wayland – KDE Plasma) | [ ] | [ ] | [ ] | [ ] | [ ] |
| Fcitx5 (X11 – XFCE/LXQt) | [ ] | [ ] | [ ] | [ ] | [ ] |
| IBus (Wayland) | [ ] | [ ] | [ ] | [ ] | [ ] |
| IBus (X11) | [ ] | [ ] | [ ] | [ ] | [ ] |
| UInput direct typing (Wayland) | [ ] | [ ] | [ ] | [ ] | [ ] |
| UInput direct typing (X11) | [ ] | [ ] | [ ] | [ ] | [ ] |

## 4. UInput Event Ordering Check (Wayland Priority)

- [ ] Confirm Backspace count matches replaced characters in Electron/Chromium/terminal.
- [ ] Confirm no compositor reordering (e.g. replacement text appearing before Backspaces finish).
- [ ] Confirm clearing/canceling mid-composition drops pending keys without emitting an extra anchor key.
