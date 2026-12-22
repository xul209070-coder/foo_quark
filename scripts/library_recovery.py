"""Verify and restore a pre-v5 library snapshot in a closed portable profile."""

import argparse
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile


APPLICATION_ID = 0x4651524B


def readonly(path):
    return sqlite3.connect(path.resolve(strict=True).as_uri() + "?mode=ro", uri=True)


def verify(db, version):
    for pragma, expected in (("application_id", [(APPLICATION_ID,)]), ("user_version", [(version,)]),
                             ("integrity_check", [("ok",)]), ("foreign_key_check", [])):
        if db.execute(f"PRAGMA {pragma}").fetchall() != expected:
            raise ValueError(f"SQLite validation failed ({pragma}, expected v{version}).")


def backup(source, target, version):
    if target.exists():
        raise FileExistsError(target)
    with closing(readonly(source)) as live, closing(sqlite3.connect(target)) as saved:
        verify(live, version)
        saved.execute("PRAGMA synchronous=FULL")
        live.backup(saved)
        saved.execute("PRAGMA journal_mode=DELETE")
        verify(saved, version)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require_closed(player):
    command = ("$ErrorActionPreference='Stop'; "
               "$running = Get-Process foobar2000 -ErrorAction SilentlyContinue; "
               "if ($running | Where-Object { !$_.Path -or $_.Path -eq $env:FOO_QUARK_RECOVERY_PLAYER }) { exit 3 }")
    environment = dict(os.environ, FOO_QUARK_RECOVERY_PLAYER=str(player))
    subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
                   env=environment, check=True, creationflags=subprocess.CREATE_NO_WINDOW)


def restore_v4(profile, snapshot):
    profile = profile.resolve(strict=True)
    snapshot = snapshot.resolve(strict=True)
    player = profile.parent / "foobar2000.exe"
    if (profile.name.casefold() != "profile" or not player.is_file() or
            not (profile.parent / "portable_mode_enabled").is_file() or
            profile == (Path(os.environ["APPDATA"]) / "foobar2000-v2").resolve()):
        raise ValueError("Select an isolated portable foobar2000 profile.")
    require_closed(player)
    folder = profile / "foo_quark"
    live = folder / "library.sqlite3"
    if live.resolve(strict=True) != live or folder.resolve(strict=True) != folder:
        raise ValueError("The live library path must be inside the portable profile.")
    for suffix in ("-wal", "-shm", "-journal"):
        if live.with_name(live.name + suffix).exists():
            raise ValueError("SQLite sidecars are present. Close the isolated host normally before recovery.")
    archive = Path(tempfile.mkdtemp(prefix="before-v4-restore-", dir=folder))
    archived = archive / "library.v5.sqlite3"
    staged = archive / "library.v4.staged.sqlite3"
    before = digest(live)
    backup(live, archived, 5)
    backup(snapshot, staged, 4)
    staged_hash = digest(staged)
    receipt = {
        "snapshot_sha256": digest(snapshot),
        "archived_v5_sha256": digest(archived),
        "restored_v4_sha256": staged_hash,
    }
    with (archive / "sha256.json").open("x", encoding="utf-8") as stream:
        json.dump(receipt, stream, indent=2)
        stream.flush()
        os.fsync(stream.fileno())
    require_closed(player)
    if digest(live) != before:
        raise ValueError("The live database changed while staging recovery.")
    if any(live.with_name(live.name + suffix).exists() for suffix in ("-wal", "-shm", "-journal")):
        raise ValueError("SQLite sidecars appeared while staging recovery.")
    os.replace(staged, live)
    if digest(live) != staged_hash:
        raise ValueError("The restored file hash differs from the verified staged copy.")
    return archived


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", type=Path, required=True)
    parser.add_argument("--snapshot", type=Path, required=True)
    args = parser.parse_args()
    try:
        archive = restore_v4(args.profile, args.snapshot)
    except (OSError, sqlite3.Error, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"Recovery stopped. {error}\n")
    print(f"Restored verified v4 snapshot. Preserved v5 library: {archive}")


if __name__ == "__main__":
    main()
