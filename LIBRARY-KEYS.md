# Native library keys, version 1

Set MEDIA_LIBRARIES to the absolute path of a private JSON object. Its keys are
lowercase category IDs. Each value is an ordinary native S3 configuration for
one distinct bucket, using Prefix `refs`, the same Mode as the primary config
and an independent credential. Use HTTPS. Set MEDIA_PRIMARY_REQUIRED=1.
Keep the primary settings entry pointed at one of the configured buckets.
Use the virtual root `/libraries` in this mode, even when the settings screen
reports a legacy store path. Never create this directory on disk.

* `/libraries/movies/library/Name.mkv` resolves via
  `refs/movies/library/Name.mkv` in the movies bucket.
* Each file reference is exactly 64 lowercase ASCII hexadecimal bytes.
  Resolve its body as `objects/movies/<id>` in that bucket. Never interpret
  the body as a URL or a free-form key. Directories use trailing slash markers.
* A write commits a fresh random payload before conditionally publishing the
  reference. Imports and renames within a library write only references. A
  library rename never requires renaming the seed. Cross-library links fail.
* Use `downloads/qbittorrent`, `downloads/sabnzbd` and `library` below
  each category. Set MEDIA_LIBRARY_TAGS to the comma-separated library IDs in
  qBittorrent. Send the matching category from the manager. Keep incomplete
  files local. Use copy imports and disable filesystem hardlinks.
* Keep a single writer per alias. A rename is a sequence of operations.
  Recover interrupted moves by checking both references before cleanup.
  Unlinking a reference retains its payload. Do not expire objects by age.
  Audit unreferenced objects offline with writers stopped, accounting for
  backups and version history. Back up refs and objects together.
* Use a new bucket per library. Existing raw-key data needs an offline
  migration. Omitting MEDIA_LIBRARIES keeps the original storage mode.
