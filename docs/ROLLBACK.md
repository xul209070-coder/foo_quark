# Install, update and rollback

## Native component

Install, update or uninstall with foobar2000's component manager. Quark data stays in the player's separate foo_quark profile directory. Export the library from the component before manual recovery.

## Optional foobox adapter

Back up the closed profile. Install the matching native component, then exit foobar2000 and run the adapter from the source repository:

    .\scripts\install-foobox.ps1 -Profile "$env:APPDATA\foobar2000-v2"

For a portable player, pass its profile path. The installer verifies known script hashes and creates the backup and rollback journal described in the README. To remove the adapter while retaining the current component and database, close the same player and run:

    .\scripts\install-foobox.ps1 -Action Rollback -Profile "$env:APPDATA\foobar2000-v2"

## v5 database rollback

The component writes a verified v4 snapshot under foo_quark/schema-backups before migrating. Use scripts/library_recovery.py with a closed portable profile to restore that snapshot and archive v5. A full rollback pairs the old DLL and scripts with their v4 database. Back up the current profile before restoring a closed-profile backup.
