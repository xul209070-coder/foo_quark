"""Exercise the archived v4 and current v5 library against a fresh isolated fixture."""

import argparse
import hashlib
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
from contextlib import closing
import sys


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from library_recovery import readonly, verify, restore_v4


def legacy_rows(path, version):
    tables = ("tracks", "playlists", "entries", "play_history", "workspace",
              "subsong_tags", "cue_sheets", "cue_targets", "track_ratings", "sqlite_sequence")
    with closing(readonly(path)) as db:
        verify(db, version)
        return {table: sorted(db.execute(f"SELECT * FROM {table}").fetchall(), key=repr)
                for table in tables}


def same(left, right, description):
    if left != right:
        raise AssertionError(description)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("v4", type=Path)
    parser.add_argument("v5", type=Path)
    args = parser.parse_args()
    v4, v5 = args.v4.resolve(strict=True), args.v5.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="foo-quark-schema-") as directory:
        portable = Path(directory)
        (portable / "portable_mode_enabled").touch()
        (portable / "foobar2000.exe").touch()
        fixture = portable / "profile" / "foo_quark"
        fixture.mkdir(parents=True)
        (fixture / ".foo-quark-schema-fixture").touch()
        live = fixture / "library.sqlite3"
        subprocess.run([v4, "seed", live], check=True)
        before = legacy_rows(live, 4)
        subprocess.run([v5, "verify", live], check=True)
        same(before, legacy_rows(live, 5), "v4 rows changed when upgrading")
        [snapshot] = (fixture / "schema-backups").glob("pre-v5-from-v4-*/library.sqlite3")
        same(before, legacy_rows(snapshot, 4), "Upgrade snapshot omitted v4 data")
        migration_hash = hashlib.sha256(live.read_bytes()).digest()
        subprocess.run([v5, "verify", live], check=True)
        same(migration_hash, hashlib.sha256(live.read_bytes()).digest(), "Opening v5 rewrote the database")
        same(len(list(snapshot.parent.parent.iterdir())), 1, "Repeat upgrade created new snapshots")
        old = subprocess.run([v4, "verify", live], capture_output=True)
        same(old.returncode, 1, "v4 source unexpectedly accepted v5")
        same(migration_hash, hashlib.sha256(live.read_bytes()).digest(), "Rejected v4 open changed the v5 file")

        subprocess.run([v5, "edit", live], check=True)
        after_edit = legacy_rows(live, 5)
        if after_edit == before:
            raise AssertionError("Expected the v5-only edit in the archive")
        archived = restore_v4(portable / "profile", snapshot)
        subprocess.run([v4, "verify", live], check=True)
        same(before, legacy_rows(live, 4), "Restored v4 does not match the original")
        same(after_edit, legacy_rows(archived, 5), "Archive lost changes made under v5")
        os.replace(archived, live)
        same(after_edit, legacy_rows(live, 5), "The archived v5 state was not recoverable")
        print("Archived v4 rejects v5 unchanged; upgrade, rollback and archived v5 recovery passed.")


if __name__ == "__main__":
    main()
