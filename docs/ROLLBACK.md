# Install, update and rollback

## Native component

Install, update or uninstall with foobar2000's component manager. Quark data stays in the player's separate foo_quark profile directory. Export the library from the component before manual recovery.

## Optional foobox adapter

Back up the closed profile. Install the matching native component, then exit foobar2000 and run the adapter from the source repository:

    .\scripts\install-foobox.ps1 -Profile "$env:APPDATA\foobar2000-v2"

For a portable player, pass its profile path. The installer verifies known script hashes and creates the backup and rollback journal described in the README. To remove the adapter while retaining the current component and database, close the same player and run:

    .\scripts\install-foobox.ps1 -Action Rollback -Profile "$env:APPDATA\foobar2000-v2"

An update from v0.4.3-beta to v0.4.4-beta keeps SQLite schema v5. To restore the previous installed version and its foobox integration, close the player and restore the prior DLL, adapter files and install receipt together from the closed-profile backup. Keep a separate copy of the current v5 library before any full-profile restore, especially if playlists have been edited since the upgrade.

## v5 database rollback

For v0.4.6-beta, keep the closed-profile backup made by the installer. To roll back the component and foobox changes, restore the previous DLL, foobox scripts and install receipt together while the player is closed. Both versions use the same v5 schema, so the repaired catalog can stay in place. To reverse the catalog repair as well, first back up the current library, then restore the pre-upgrade library and metadb from the same snapshot.

The component writes a verified v4 snapshot under foo_quark/schema-backups before migrating. Use scripts/library_recovery.py with a closed portable profile to restore that snapshot and archive v5. A full rollback pairs the old DLL and scripts with their v4 database. Back up the current profile before restoring a closed-profile backup.
