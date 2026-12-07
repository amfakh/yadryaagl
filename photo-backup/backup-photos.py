#!/usr/bin/env python3
"""Back up Petit Planet photos as plain image files.

Takes the PNGs in the game's PhotoAlbum folder and the photo cache in
PetitPlanet_Data/Persistent/PhData/<uid>/. A cached photo (<ms timestamp>.cache) is XORed with
the 4-byte little-endian UID of its folder.

JPEGs go to <out_dir>/shared/: the game's own shots are PNG, and the cached JPEGs look like
downloaded uploads.

Usage: ./backup-photos.py <out_dir> [game_dir]

game_dir defaults to the one yaagl has installed the game into.
"""

import datetime
import os
import struct
import sys
from pathlib import Path


def yaagl_game_dir() -> Path:
    """Return the game folder from yaagl's settings."""
    setting = Path.home() / "Library/Application Support/Yaagl PP OS/.storage/game_install_dir.neustorage"
    return Path(setting.read_text().strip())


def decrypt(src: Path) -> bytes:
    """Return the plain image of one cached photo, keyed by the UID that names its folder."""
    data = src.read_bytes()
    key = struct.pack("<I", int(src.parent.name)) * (len(data) // 4 + 1)
    return (int.from_bytes(data, "little") ^ int.from_bytes(key[: len(data)], "little")).to_bytes(len(data), "little")


def save(out: Path, stem: str, data: bytes) -> None:
    """Write one photo named and timestamped by its capture time (milliseconds since 1970)."""
    taken = int(stem) / 1000
    ext = "png"
    if not data.startswith(b"\x89PNG"):
        ext, out = "jpg", out / "shared"
        out.mkdir(exist_ok=True)
    dst = out / f"{datetime.datetime.fromtimestamp(taken):%Y-%m-%d_%H-%M-%S}_{stem}.{ext}"
    dst.write_bytes(data)
    os.utime(dst, (taken, taken))


def main(out: Path, game: Path) -> None:
    """Export every photo once, preferring the PhotoAlbum file over its cached copy."""
    album = {f.stem: f for f in (game / "PhotoAlbum").glob("*.png")}
    cache = {f.stem: f for f in (game / "PetitPlanet_Data/Persistent/PhData").glob("*/*.cache")}
    if not album and not cache:
        sys.exit(f"no photos found in {game}")
    out.mkdir(parents=True, exist_ok=True)
    for stem, f in album.items():
        save(out, stem, f.read_bytes())
    for stem in cache.keys() - album.keys():
        save(out, stem, decrypt(cache[stem]))
    print(f"{len(album.keys() | cache.keys())} photos -> {out} ({len(album)} from PhotoAlbum)")


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]) if sys.argv[2:] else yaagl_game_dir())
