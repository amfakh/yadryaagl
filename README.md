# yaagl-pp-extender

Extend your PP with this repo. It has fixes and extras for Petit Planet on macOS through
[yaagl](https://github.com/yaagl/yet-another-anime-game-launcher) ("Yaagl PP OS").

- [`yadryaagl/`](yadryaagl) shows Discord presence while the game runs. The name is short for yet
  another Discord RPC for yet another anime game launcher.
- [`fullscreen-fix/`](fullscreen-fix) stops [hot corners from firing](#fullscreen-fix-hot-corners-fire-in-game)
  while the game is borderless fullscreen.
- [`borderless-window/`](borderless-window) [takes the title bar off](#borderless-window) the game's
  Windowed mode.
- [`photo-upload-fix/`](photo-upload-fix) patches yaagl's ARM64 Wine so
  [photo uploads and favorites](#wine-fix-photo-upload-fails-gagal-mengunggah-foto) stop failing.
- [`photo-backup/`](photo-backup) [exports your in-game photos](#photo-backup) as image files.

## Install everything

With the game closed:

```sh
./install.sh
```

Use `./install.sh capture` for the other [fullscreen fix mode](#fullscreen-fix-hot-corners-fire-in-game).
You can also install each part on its own.

## yadryaagl: Discord presence

yaagl has no Discord support, and a Wine game cannot reach Discord on macOS by itself: the game
talks to the Windows named pipe `\\.\pipe\discord-ipc-N`, while Discord for Mac listens on a Unix
socket. This small macOS daemon fills the gap and shows **Playing Petit Planet** while the game runs.

### What it does

- While `PetitPlanet.exe` runs, it publishes a basic "Playing" activity with elapsed time, using
  Petit Planet's application ID from Discord's public game catalog.
- It also runs a small Windows helper (`discord-bridge.exe`) inside the game's Wine prefix. The
  helper creates `discord-ipc-0` to `discord-ipc-9` and relays the frames to Discord's Unix socket,
  so if the game publishes its own Rich Presence, that replaces the basic one.

The presence works without patching yaagl or Wine, injecting a DLL or using your Discord account
token. The Wine fix further down is separate and optional.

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

The script builds a universal binary, copies it with `discord-bridge.exe` to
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
- How you start the game does not matter. The daemon picks up any `PetitPlanet.exe` running under
  one of your user's `wineserver` processes.
- Petit Planet uses the Discord Social SDK and may never open the pipe, in which case only the basic
  presence shows.
- Discord's Activity Privacy settings still decide who sees the activity.
- Discord Quests ("Play Petit Planet for 15 minutes") do not progress. They rely on Discord's own
  game detection, which lists Petit Planet only as `petitplanet.exe` on Windows, so a presence sent
  over RPC does not count. No activity badges showed up with it either. Installing the Windows
  Discord client in the Wine prefix does not help, because it only shows a blank window.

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

The script patches `~/Library/Application Support/Yaagl PP OS/wine/lib/wine/aarch64-unix/ntdll.so`,
or the path you give as the first argument. It keeps the original as `ntdll.so.orig` and re-signs the
file ad hoc. The patch takes effect the next time the game starts.

Run it again after yaagl installs or updates Wine. It tells you if the file is already patched, and
stops without writing if the build does not have the expected code. To undo, move `ntdll.so.orig`
back over `ntdll.so`.

## Fullscreen fix: hot corners fire in game

The game runs borderless fullscreen, so moving the cursor into a screen corner fires the macOS hot
corner. Pick one mode, with the game closed. Run the script again to switch.

| Command | How it works | Overlays from other apps (screenshot tools, picture-in-picture) |
|---|---|---|
| `./fullscreen-fix/fullscreen-fix.sh` or `./fullscreen-fix/fullscreen-fix.sh corners` | A LaunchAgent makes hot corners need Command while the game runs, then puts the previous modifiers back. The Dock restarts on each change | Show |
| `./fullscreen-fix/fullscreen-fix.sh capture` | Wine captures the display (`CaptureDisplaysForFullscreen` in the prefix's `user.reg`) | Do not show |

`./fullscreen-fix/fullscreen-fix.sh uninstall` removes either one.

## Borderless window

In Windowed mode the game has a macOS title bar. In the fullscreen modes it covers the whole
screen, and Wine then keeps it above every other app, so picture-in-picture windows stay hidden.
yaagl has no way to pass Unity's `-popupwindow` argument, so `borderless.exe` does the same from
inside Wine: when the game window has a title bar, it removes it and fits the window to the screen
minus the menu bar and the Dock.

Set **Mode Tampilan** to **Windowed** in the game's graphics settings, then install with the game
closed:

```sh
./borderless-window/install.sh
```

The script copies `borderless.exe` into the prefix and registers it under
`HKLM\Software\Microsoft\Windows\CurrentVersion\RunServices`, so Wine starts it with every
session of the prefix. It quits as soon as neither the game nor `steam.exe` or `cmd.exe` runs, so
yaagl's waits for the Wine server are not held up. `./borderless-window/install.sh uninstall`
removes it.

The window still touches the bottom corners of the screen, so keep the
[fullscreen fix](#fullscreen-fix-hot-corners-fire-in-game) in `corners` mode against hot corners.
To rebuild the helper, install `mingw-w64` with Homebrew and run:

```sh
x86_64-w64-mingw32-gcc -O2 -municode -mwindows -s -o borderless-window/borderless.exe borderless-window/borderless.c
```

## Photo backup

Saves your photos at full size, so you don't have to download them one by one in game. Needs
`python3`:

```sh
./photo-backup/backup-photos.py ~/Pictures/PetitPlanet
```

Files are named and dated by capture time. Running it again rewrites the same files and adds new
ones. The game folder comes from yaagl's settings; pass another one as the second argument.

JPEGs go to a `shared/` subfolder. This is a guess from the file shape: your own shots are PNG, while
the cached JPEGs look like downloaded uploads. Photos the game takes by itself are PNG with nothing
to tell them apart, so they stay with yours.

The photos come from `PhotoAlbum/` (plain PNG) and `PetitPlanet_Data/Persistent/PhData/<uid>/` in
the game folder. The second one is a cache, XORed with the UID as 4 little-endian bytes, so a photo
this install never loaded is not there. The export skips the other cached images (`XhsPostData`,
`PhotoWallPostData`, `PhDataLLm`).

## Files

| File | Purpose |
|---|---|
| `install.sh` | Install everything |
| `yadryaagl/yadryaagl.c` | Watcher, relay and basic presence in one binary |
| `yadryaagl/bridge.c` | Source of the Windows helper |
| `yadryaagl/discord-bridge.exe` | Prebuilt helper (mingw-w64, built from `bridge.c`) |
| `yadryaagl/build.sh`, `yadryaagl/install.sh` | Build, and install as a LaunchAgent |
| `fullscreen-fix/fullscreen-fix.sh` | Hot corner fix, with its own LaunchAgent |
| `borderless-window/borderless.c`, `borderless.exe` | Source and prebuilt borderless helper |
| `borderless-window/install.sh` | Register the helper in the Wine prefix |
| `photo-upload-fix/fix-ntdll-iosb.py` | Patch for yaagl's ARM64 Wine |
| `photo-backup/backup-photos.py` | Photo export |

`bridge.c` is the Wine-side Discord IPC bridge from [Highball](https://github.com/amfakh/highball), unchanged. Its
environment variables keep the `HIGHBALL_DISCORD_*` names.

## License

GPL-3.0, same as Highball. See [LICENSE](LICENSE).
