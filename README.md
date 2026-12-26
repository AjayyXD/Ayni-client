# phone-remote

A pocket remote for your Linux laptop. It runs on your phone (Termux, inside tmux if you like), talks to the laptop over SSH and drives `musicctl` and `screenctl` there. Each call returns one JSON object, which the UI is built from.

## Requirements

| Where  | Needs |
|--------|-------|
| Phone  | `openssh`, `make`, a C compiler (`clang`), `sshpass` only if you keep a password, AVNC for screen viewing |
| Laptop | `sshd`, `musicctl` in PATH; `screenctl` and `wayvnc` over a tailnet for screen sharing |

## Build

```sh
pkg install openssh make clang      # Termux
make                                # binary: build/phone-remote
make demo                           # try the UI with a fake player
make install                        # optional
```

## Usage

```
phone-remote            start (the first run asks for connection details)
phone-remote demo       fake player, no laptop needed
phone-remote setup      install your SSH key on the laptop and drop the password
phone-remote reconfig   re-enter the connection details
```

## Controls

- **Menu:** up/down choose, Enter open, `m` music, `d` screen, `s` shell, `q` quit.
- **Music:** Space play/pause, `n`/`b` next/previous, left/right seek 10 s, up/down volume, `m` mute, `s` shuffle, `r` repeat, `x` stop, `o` choose player, `f` refresh, `?` help, Esc menu.
- **Screen:** `m` mirror, `e` extend, `o` open viewer, `x` stop, `z` size, `p` position, `f` fps, `c` cursor, `d` output, `r` refresh, Esc menu.
- **Shell:** a full terminal on the laptop; `exit` returns to the menu.

Everything is also tappable.

## Configuration

Stored in `~/.config/phone-remote.conf` with mode 600.

| Key | Meaning |
|-----|---------|
| `host` | One or more comma-separated IPs or names, tried in order; `auto` scans the Wi-Fi /24 |
| `port`, `user` | SSH port and user |
| `password` | Leave empty for key authentication (recommended: run `setup`) |
| `key` | Optional identity file |
| `subnet` | Network to scan for `auto`, e.g. `192.168.1` |
| `last_host` | Last address that worked (updated automatically) |
| `musicctl`, `screenctl` | Name or full path on the laptop |

`auto` only accepts a machine presenting the already pinned host key, so log in once (or run `setup`) before relying on it.

## Layout

| File (`src/`) | Responsibility |
|------|----------------|
| `main.c` | arguments and startup |
| `state.c` | state shared between modules |
| `config.c` | load, save, first-run setup |
| `ssh.c` | ssh/sshpass commands, key install |
| `net.c` | LAN scan and connecting |
| `json.c` | small JSON reader |
| `music.c`, `screen.c`, `sysinfo.c` | musicctl, screenctl and laptop info |
| `jobs.c` | request queue, async polling, reconnect |
| `demo.c` | fake player |
| `canvas.c` | terminal renderer |
| `ui.c`, `ui_menu.c`, `ui_music.c`, `ui_screen.c` | widgets and pages |
| `input.c` | keys and touch |
| `terminal.c` | raw mode, shell, main loop |
| `util.c` | clock and toast messages |

Headers are in `include/`, build output in `build/`.
