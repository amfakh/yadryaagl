# yaagl-pp-fixer

Fixes and extras for Petit Planet on macOS through
[yaagl](https://github.com/yaagl/yet-another-anime-game-launcher) ("Yaagl PP OS").

- [`yadryaagl/`](yadryaagl): Discord presence while the game runs (yet another Discord RPC for
  yet another anime game launcher).
- [`fullscreen-fix/`](fullscreen-fix): keeps hot corners from firing while the game is borderless
  fullscreen, see [Fullscreen fix](#fullscreen-fix-hot-corners-fire-in-game).
- [`photo-upload-fix/`](photo-upload-fix): a patch for yaagl's ARM64 Wine so photo uploads and favorites stop
  failing, see [Wine fix](#wine-fix-photo-upload-fails-gagal-mengunggah-foto).

## Install everything

With the game closed:

```sh
./install.sh
```

`./install.sh capture` picks the other [fullscreen fix mode](#fullscreen-fix-hot-corners-fire-in-game).
Each part also installs on its own, as described below.

## yadryaagl: Discord presence

A small macOS daemon that shows **Playing Petit Planet** on Discord while the game runs through
[yaagl](https://github.com/yaagl/yet-another-anime-game-launcher) (Wine). yaagl itself has no Discord
support, and a Wine game cannot reach Discord on macOS on its own: the game talks to the Windows
named pipe `\\.\pipe\discord-ipc-N`, while Discord for Mac listens on a Unix socket.

### What it does

- **Basic presence.** While `PetitPlanet.exe` runs, it publishes a "Playing" activity with elapsed
  time, using Petit Planet's application ID from Discord's public game catalog.
- **Rich Presence pass-through.** It runs a small Windows helper (`discord-bridge.exe`) inside the
  game's Wine prefix. The helper creates `discord-ipc-0` to `discord-ipc-9` and relays the frames to
  Discord's Unix socket. If the game publishes its own presence, that replaces the basic one.

The presence needs no yaagl patch, no Wine patch, no DLL injection and no Discord account token.
The Wine fix below is separate and optional.

### How it works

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

### Install

Needs only `clang` (Xcode command line tools). Discord for Mac must be running.

```sh
./yadryaagl/install.sh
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

### Limitations

- Only Petit Planet. The game is the `GAME_EXE` and `GAME_APP_ID` constants in `yadryaagl/yadryaagl.c`.
- It does not care how the game was started. Anything with `PetitPlanet.exe` under a `wineserver` of
  your user is picked up.
- Petit Planet uses the Discord Social SDK and may never open the pipe, in which case only the basic
  presence shows.
- Discord's Activity Privacy settings still decide who sees the activity.
- Discord Quests ("Play Petit Planet for 15 minutes") do not progress. They rely on Discord's own
  game detection, which lists Petit Planet only as `petitplanet.exe` on Windows, so a presence sent
  over RPC does not count. Activity badges were not seen with it either. The Windows Discord client
  installed in the Wine prefix only shows a blank window.

## Wine fix: photo upload fails ("Gagal mengunggah foto")

With yaagl's ARM64 Wine (`wine-11.22-alpha-1-arm64`), posting a photo to the in-game SNS or saving
a favorite fails now and then, and keeps failing until the game restarts. The game log then has:

```
err:virtual:virtual_setup_exception nested exception on signal stack addr ...
```

Wine writes the async I/O status with `stlr`, which raises an alignment fault on Apple Silicon when
the game's `IO_STATUS_BLOCK` is unaligned. On ARM64EC that write can run inside the suspend signal
handler, where Wine cannot handle the fault, so it kills the thread that does the upload.
`fix-ntdll-iosb.py` patches Wine's `ntdll.so` to use a barrier and a plain store there instead.
It needs `python3` and `codesign` (Xcode command line tools):

```sh
./photo-upload-fix/fix-ntdll-iosb.py
```

The patch takes effect the next time the game starts. It patches `~/Library/Application Support/Yaagl PP OS/wine/lib/wine/aarch64-unix/ntdll.so` (or the
path given as the first argument), keeps the original as `ntdll.so.orig` and re-signs the file ad
hoc. Run it again after yaagl installs or updates Wine; it says so when the file is already patched,
and stops without writing when the build does not have the expected code. To undo, move
`ntdll.so.orig` back over `ntdll.so`.

## Fullscreen fix: hot corners fire in game

The game runs borderless fullscreen, so moving the cursor into a screen corner fires the macOS hot
corner. Pick one mode, with the game closed. Run the script again to switch.

| Command | How it works | Overlays from other apps (screenshot tools, picture-in-picture) |
|---|---|---|
| `./fullscreen-fix/fullscreen-fix.sh` or `./fullscreen-fix/fullscreen-fix.sh corners` | A LaunchAgent makes hot corners need Command while the game runs, then puts the previous modifiers back. The Dock restarts on each change | Show |
| `./fullscreen-fix/fullscreen-fix.sh capture` | Wine captures the display (`CaptureDisplaysForFullscreen` in the prefix's `user.reg`) | Do not show |

`./fullscreen-fix/fullscreen-fix.sh uninstall` removes either one.

## Files

| File | Purpose |
|---|---|
| `install.sh` | Install everything |
| `yadryaagl/yadryaagl.c` | Watcher, relay and basic presence in one binary |
| `yadryaagl/bridge.c` | Source of the Windows helper |
| `yadryaagl/discord-bridge.exe` | Prebuilt helper (mingw-w64, built from `bridge.c`) |
| `yadryaagl/build.sh`, `yadryaagl/install.sh` | Build, and install as a LaunchAgent |
| `fullscreen-fix/fullscreen-fix.sh` | Hot corner fix, with its own LaunchAgent |
| `photo-upload-fix/fix-ntdll-iosb.py` | Patch for yaagl's ARM64 Wine |

`bridge.c` is the Wine-side Discord IPC bridge from [Highball](https://github.com/amfakh/highball), unchanged. Its
environment variables keep the `HIGHBALL_DISCORD_*` names.

## License

GPL-3.0, same as Highball. See [LICENSE](LICENSE).
