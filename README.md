# yadryaagl

Yet another Discord RPC for Yet another anime game launcher.

A small macOS daemon that shows **Playing Petit Planet** on Discord while the game runs through
[yaagl](https://github.com/yaagl/yet-another-anime-game-launcher) (Wine). yaagl itself has no Discord
support, and a Wine game cannot reach Discord on macOS on its own: the game talks to the Windows
named pipe `\\.\pipe\discord-ipc-N`, while Discord for Mac listens on a Unix socket.

## What it does

- **Basic presence.** While `PetitPlanet.exe` runs, it publishes a "Playing" activity with elapsed
  time, using Petit Planet's application ID from Discord's public game catalog.
- **Rich Presence pass-through.** It runs a small Windows helper (`discord-bridge.exe`) inside the
  game's Wine prefix. The helper creates `discord-ipc-0` to `discord-ipc-9` and relays the frames to
  Discord's Unix socket. If the game publishes its own presence, that replaces the basic one.

No yaagl patch, no Wine patch, no DLL injection, no Discord account token.

## How it works

1. Every 2 seconds the daemon looks for a process whose command line ends in `PetitPlanet.exe`.
2. It finds the `wineserver` that serves that process (they share a Unix socket pair). The wineserver
   gives the prefix, the Wine loader and the sync settings, because Wine clears the environment of
   its child processes.
3. It starts `discord-bridge.exe` in that prefix with the wineserver's environment, so the sync mode
   matches.
4. The helper connects back to a token-protected loopback listener inside the daemon, which forwards
   frames to Discord and replaces the Windows PID in `SET_ACTIVITY` with the daemon's PID.
5. When the game exits, the helper is stopped. A live helper would keep the prefix's wineserver
   running and yaagl would wait on it forever.

## Install

Needs only `clang` (Xcode command line tools). Discord for Mac must be running.

```sh
./install.sh
```

This builds a universal binary, copies it with `discord-bridge.exe` to
`~/Library/Application Support/yadryaagl/`, and loads the LaunchAgent `com.amfakh.yadryaagl`
(starts at login).

Log: `~/Library/Application Support/yadryaagl/yadryaagl.log`

Uninstall:

```sh
launchctl bootout gui/$(id -u)/com.amfakh.yadryaagl
rm ~/Library/LaunchAgents/com.amfakh.yadryaagl.plist
rm -r ~/Library/Application\ Support/yadryaagl
```

## Limitations

- Only Petit Planet. The game is the `GAME_EXE` and `GAME_APP_ID` constants in `yadryaagl.c`.
- It does not care how the game was started. Anything with `PetitPlanet.exe` under a `wineserver` of
  your user is picked up.
- Petit Planet uses the Discord Social SDK and may never open the pipe, in which case only the basic
  presence shows.
- Discord's Activity Privacy settings still decide who sees the activity.

## Files

| File | Purpose |
|---|---|
| `yadryaagl.c` | Watcher, relay and basic presence in one binary |
| `bridge.c` | Source of the Windows helper |
| `discord-bridge.exe` | Prebuilt helper (mingw-w64, built from `bridge.c`) |
| `build.sh`, `install.sh` | Build, and install as a LaunchAgent |

`bridge.c` is the Wine-side Discord IPC bridge from [Highball](https://github.com/amfakh/highball), unchanged. Its
environment variables keep the `HIGHBALL_DISCORD_*` names.

## License

GPL-3.0, same as Highball. See [LICENSE](LICENSE).
