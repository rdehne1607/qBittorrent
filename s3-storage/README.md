> Legacy optional launcher. For direct bucket and OAuth configuration in the web UI use [native storage](../STORAGE.md).

# S3 storage for qBittorrent

Use the directory for completed, closed files or a .torrent export folder. Keep incomplete pieces, active seeding data and session/resume files on local storage. For completed-file moves test copy speed, hashing and seeding before adopting a remote save path. Disable daemon mode.

The sample data path is `/srv/media/torrents`.

The optional `media-s3` launcher belongs to this application. Run it as the service account in place of the normal foreground command. There is no central storage server or sidecar to run. With the normal command, the application keeps its existing filesystem behavior. The launcher accepts S3 URIs in JSON and presents a directory to the application. Do not paste an S3 URI into a path field.

## Select a mode

| Mode | Behavior | Requirements |
| --- | --- | --- |
| `run` | Live bucket view with rclone VFS. Reads are cached and writes are queued when files close. The launcher checks mount health, stops the app if a mount disappears, and checks pending uploads before unmounting. | Linux, FUSE 3, accessible /dev/fuse, permission to mount, and a persistent private cache. |
| `stage` | Restores a full working copy on first start and uploads a new verified snapshot after the foreground process exits with status 0. No live write-through. | Linux, local capacity for the entire working copy and a private, single-writer prefix. No FUSE or mount privileges. |

Both modes need Python 3.9+ and rclone on PATH. Tested with rclone 1.76.1. For live mode also install fusermount3. Run the launcher and the application under the same UID. Avoid daemon mode, launchers that exit after forking, and entrypoints which change UID. A mount is private to the service account. Do not put a database, its WAL, a lock file, an incomplete download, a frequently rewritten torrent, or a transcode directory on an object mount. Keep the application data directory local unless the application-specific instructions explicitly describe a split. S3 lacks filesystem hardlinks, atomic directory renames and cross-client locking.

## Setup

1. Create a private bucket. Select a dedicated prefix and one writer. Restrict IAM permissions to listing the prefix and reading its objects. Writers also need put, delete, multipart and any applicable encryption permissions. Keep a backup and consider bucket versioning.
2. Copy `store.example.json` to a private configuration path. Replace the bucket, prefix, region and paths. The mount and cache must be distinct absolute directories without symlinks. Start with an empty mount directory and a private cache owned by the service with permissions 0700. Do not mount over existing data. Define additional non-overlapping array entries if needed. Keep cache and data directories on persistent volumes.
3. For compatible storage add `"endpoint": "https://objects.example.net"` and optionally `"pathStyle": true`. The default is path-style addressing for custom endpoints and virtual-host addressing for AWS. HTTP is accepted only on loopback. Use provider-supported AWS credentials, preferably a workload role. Static credentials use AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY, optionally AWS_SESSION_TOKEN. Never place secrets in the JSON or in the image. The launcher removes AWS_* and RCLONE_* variables from the application child. Other credential sources such as a service role may still be available to the child.
4. Use the following commands from this directory. Replace the configuration and executable paths. Run `init` once with a writer on the selected prefix. It records the endpoint and bucket identity in a hidden object. Readers with `"readOnly": true` use `check` after a writer has initialized the prefix.

```sh
./media-s3 /etc/media/store.json init
./media-s3 /etc/media/store.json check
./media-s3 /etc/media/store.json run /path/to/application foreground-arguments
```

For an unprivileged container or installed service with enough local space, use `stage` instead of `run`. The launcher refuses to switch an existing snapshot prefix into live mode. Assign a different prefix to each mode.

### Offline import

With writers stopped, use a one-entry configuration and an absolute source directory that is separate from both configured paths. The following command copies files, refuses to overwrite different files, and verifies downloaded bytes. It never deletes source files. Check for symlinks and special files first, as the transfer is intended for regular files. Import before the first staged snapshot.

```sh
./media-s3 /etc/media/store.json import /srv/existing-library
```

### Installed service or container

For systemd set ExecStart to the full launcher command, use a protected EnvironmentFile, set KillMode=mixed and allow at least five minutes for shutdown plus any large snapshot upload. For containers include this directory and its dependencies in the application's own image. The following example layer is for a Debian-based application image. Restore the original non-root service user and substitute the image's actual foreground command, including any required arguments. Build the modified source first. Older upstream images lack the OAuth and metadata changes.

```dockerfile
USER root
RUN apt-get update && apt-get install -y --no-install-recommends python3 rclone fuse3 ca-certificates
COPY --chmod=755 s3-storage/media-s3 /usr/local/bin/media-s3
USER 1000:1000
ENTRYPOINT ["/usr/local/bin/media-s3", "/etc/media/store.json", "stage"]
CMD ["/opt/app/server"]
```

Provide the JSON as a read-only bind mount and persist the parent paths of the cache and working directory. Run initialization as a one-off command overriding the entrypoint. Set a stop grace period long enough to finish uploads. For live mode the container runtime must permit FUSE mounts. Exposing the device alone can be insufficient. If the host forbids mounts, use stage mode or a mount managed on the host. Do not give the service unrestricted host privileges.

### Reliability and recovery

* Live mode uses a soft cache limit. Allow room for all open and dirty files. Preserve the cache after failed writes or interrupted shutdown and restart with the same settings. A successful local close does not prove remote durability. Use a single writer per object and allow for directory cache delays between applications.
* Stage mode retains the working copy and cache binding across restarts. New files are local until a successful stop. Each successful stop creates a **full additional copy** in .media-s3-snapshots, downloads it for verification and publishes a small .media-s3-commit-* marker. It never deletes old snapshots. Plan for storage and egress costs. Use a dedicated prefix, not a shared media view. Do not modify reserved .media-s3-* names.
* To restore, point the same configuration at a fresh empty working directory and a fresh cache. The launcher uses the most recent committed snapshot. Preserve both original directories after a crash or failed upload. A changed remote generation prevents a stale working copy from committing. Do not use concurrent writers. There is no distributed lock.
* The launcher never takes over an existing mount or automatically falls back from live to stage mode. Use the application's normal foreground command without the launcher only after reconnecting any configured directories to valid local storage.

### Verification

Run `python3 test_storage.py` with rclone on PATH. The test uses a temporary authenticated S3 endpoint on loopback, generated data and private Unix sockets. It tests immutable import, destination checks, VFS read/write and draining, a staged launch and a fresh restore. Set TEST_FUSE=1 to additionally test a real temporary mount on a host that allows FUSE. No production credentials or buckets are needed.
