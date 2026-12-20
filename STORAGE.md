# Storage and OAuth

Build the modified checkout and frontend, then start the application with its regular command. Each application connects to S3 directly. No mount, helper process, preload, privileged device or executable patch is needed. On musl, use the application's normal musl-compatible runtime and dependencies.

## Build and upgrade

* **Radarr, Sonarr, Lidarr, Readarr, Ombi and Jellyfin** use the AWS SDK for .NET. NuGet restores AWSSDK.S3. Deploy the complete publish output, including dependencies and resources.
* **Bazarr and SABnzbd** use boto3. Install the checkout's requirements in the application environment. Include the media_settings directory with the Python package.
* **qBittorrent** uses libtorrent disk callbacks. Use the object root for the default save path and enable **Keep incomplete torrents in** with a local directory to upload automatically on completion. Reverse those locations for S3 to local moves. Use **Set location** for an existing torrent. A writable prefix is required for moves in either direction.

Before upgrading, flush pending writes with the previous release and stop it. Back up the settings and local data. Deploy a clean application build. If an older musl installation modified its executable or Python interpreter, replace that executable with a clean build or recreate the virtual environment. Preserve the settings directory, including admin.key and settings.json. Existing primary and primary-ro configurations use the same path identity.

The older archive, library and reader mirror modes are retired. Before switching builds, finish syncing with the old version and save Local only. If the old mode prevents startup, back up settings.json and set only its Mode value to an empty string while stopped. Keep the original files until you have checked the new library. No local data is migrated automatically.

## First start

Set MEDIA_SETTINGS_DIR to an absolute, persistent directory writable by the service account. Use one private directory per instance. For an unprivileged container mount a configuration volume owned by its UID and keep the normal entry point. Open the application's base URL followed by `/media-settings` over HTTPS or loopback. Enter the key from `$MEDIA_SETTINGS_DIR/<application>/admin.key`. Application names are case sensitive, including jellyfin, qBittorrent and sabnzbd. This key controls both authentication and storage. Keep it private.

## Primary S3 storage

1. First start the application without the required-storage flag. Open **Storage and OAuth**. Choose a primary mode. Enter an existing bucket, dedicated prefix without surrounding slashes, region and S3 key pair. A session token is optional. For AWS leave Endpoint blank. For another provider enter an HTTPS origin and select path style if required. HTTP is limited to loopback.
2. Grant list and read permissions for the prefix. A writer also needs put, copy, delete, multipart and abort permissions. Use a trusted bucket, enable versioning and use a single writer per prefix. Primary mode propagates deletions and renames. Avoid overlapping writable prefixes. Use **Test connection** for a listing check, then **Save settings**. No automatic import or migration takes place.
3. Restart the application. Use the displayed absolute path ending in `/objects` as described below. Enter it directly if a folder picker cannot browse there. Never create it on disk. Test a disposable file and verify the result in S3. Use copy imports and disable hardlinks. Keep databases, settings and temporary processing caches local.
4. Set `MEDIA_PRIMARY_REQUIRED=1` on subsequent starts to refuse startup if the SDK, primary configuration or bucket listing check fails. The check runs at startup. Stop writers and use **Flush primary writes** before changing stores. Check for errors, confirm remote objects and restart after saving. An abrupt stop can lose uncommitted writes.
5. When upgrading a mounted installation, flush and stop the old writer, detach the old mount and remove its startup instructions. Keep the same bucket and prefix. Replace old paths ending in `/primary` with the displayed path in library roots, downloads and remote path mappings. Verify existing objects before scanning or enabling cleanup. A new installation does not migrate local files automatically.

### Application paths

* **Radarr and Sonarr** use the object root for the movie or series library. Use copy imports. Their disk providers support enumeration, metadata, seekable streams and transfers. Media probes use temporary signed object URLs.
* **Lidarr and Readarr** use the music or book root. Audio tags use seekable streams. Readarr can open EPUB archives from a stream. Keep Calibre databases local.
* **Jellyfin** accepts library roots through the managed filesystem. Static playback uses a seekable stream with byte ranges. FFmpeg and FFprobe receive time-limited URLs for single-file inputs. Keep transcodes local. Use a read-only prefix for a shared library.
* **Ombi** accepts `--storage` for database.json and daily logs. Set `OMBI_SQLITE_PATH` to a separate absolute local directory before selecting a remote storage path. Use a private prefix. A read-only store cannot receive logs.
* **qBittorrent** uses libtorrent disk callbacks. Use the object root for the default save path and enable **Keep incomplete torrents in** with a local directory to upload automatically on completion. Reverse those locations for S3 to local moves. Use **Set location** for an existing torrent. A writable prefix is required for moves in either direction.
* **SABnzbd** publishes successful jobs under the primary prefix automatically. Keep the Completed Download Folder on a local temporary volume outside the object root. Unpackers and scripts use this working space. It must fit the active jobs. After successful uploads and size verification, the app removes temporary outputs and records their object path in history. Existing keys cause a conflict. Inspect retained files and any partial remote job before retrying.
* **Bazarr** uses the prefix for subtitles. Configure the absolute custom subtitle folder or an appropriate path mapping. Saving, indexing, reading and deleting subtitles use the SDK. External synchronization programs still require local inputs.

Remote paths only work at integrated call sites. Filesystem watchers, arbitrary plugins, external scripts and tools that only accept local paths cannot resolve these names. Schedule scans for external changes. Signed inputs are temporary bearer URLs valid for up to six hours or the credential lifetime. Protect process arguments and diagnostic logs. Confirm that the provider is reachable by your tools.

### Data access and limitations

* Listing and metadata requests use S3 LIST and HEAD. File reads use ranged requests. There is no local media tree or disk mirror.
* Random writes buffer at most one 16 MiB dirty block per active file in the SDK. Additional dirty blocks are held as temporary objects under `.media-pending/` in the bucket. Sync and close publish regular objects. Larger files use multipart uploads. Some operations also use server-side copies. A successful write call alone does not establish durability. Flush or close the stream and check for errors. Allow shutdown time for pending multipart operations. Monitor abandoned multipart uploads and leftover staging objects after crashes. Do not delete active staging objects.
* Multipart uploads group cache blocks into larger parts as needed, up to 10,000 parts of 5 GiB each. Provider and SDK object limits still apply. Free space is synthetic. The bucket provider controls quotas. File ownership and timestamps are server-controlled. Hardlinks, symbolic links and POSIX locks are unsupported. Open files can prevent renames and deletes. Renames use copy, size verification and deletion, and are not atomic. Failure can leave both names. Use a provider with conditional puts, range GETs and multipart copy operations.
* Avoid primary storage for databases and heavy temporary unpacking. Small random writes can generate substantial S3 requests. Keep the temporary download and unpack cache separate if possible. Test the provider's cost and performance on representative data before a large import. No configuration converts an existing local directory into a bucket automatically.

### qBittorrent moves

With S3 enabled, one ordered disk worker handles both local and remote torrent files. Move requests flush open handles, preflight file conflicts, stream the data and compare sizes and SHA-256 digests. The worker attempts source deletion only after all copies verify. It honors libtorrent's replace, fail-on-conflict and keep-existing policies. Keeping a conflicting destination requests a recheck and leaves that source intact. Path-only resets do not copy files. Use a dedicated destination and avoid concurrent changes. A failed move may leave partial results at the destination. Check both locations before retrying or deleting anything. Verification reads the destination again and can incur network charges. Local incomplete downloads require space for the active torrent. For direct download with no full local copy use S3 for both locations.

## OAuth

Use separate login and service registrations. Use the public HTTPS URL without a trailing slash, the issuer, token and introspection endpoints, client ID and secret, API scope and comma-separated client allowlist. Outbound targets take a JSON object such as `{"https://movies.example.net":"radarr.api"}`. Set the corresponding API key to `oauth` in the application's existing integration. Allowed machine clients receive API-key-equivalent access. The provider must support client credentials, resource audiences and bearer-authorized token introspection.

Use the browser login fields for interactive authentication. For Sonarr, Radarr and Bazarr follow the page's link instructions for their existing OIDC settings. For Jellyfin provide a platform client map and subject bindings to existing user IDs. For the other five apps use the callback ending in `/oauth/callback` and one allowed subject. Keep a working local recovery login.

Save and restart. Nonempty UI values override the corresponding MEDIA_OAUTH_* environment variables at startup. Clearing a field restores the environment fallback. Blank password fields retain saved secrets unless you explicitly select Clear. Settings are stored in a private 0600 JSON file on disk in plaintext. Restrict backups as well. To recover from invalid settings stop the app, preserve the instance directory, move settings.json aside and restart. Retain the storage index and working files.
