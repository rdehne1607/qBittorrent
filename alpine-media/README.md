# qBittorrent on Alpine

Run the standalone linux/amd64 image as UID and GID 1000. Persist /config and give this user write access to the volume. Use one volume per instance. Starting the image accepts the qBittorrent legal notice. Read it before running. The initial temporary WebUI password is in the container log.

```sh
podman run -d --name qbittorrent --cap-drop=all --security-opt=no-new-privileges \
  -v qbittorrent-config:/config:U -p 127.0.0.1:8080:8080 ghcr.io/rdehne1607/qbittorrent:media-alpine
```

Finish setup at http://127.0.0.1:8080/ before exposing the service. Use /media-settings for storage and OAuth. The settings key is under /config/media-native/qBittorrent/admin.key. See [storage and OAuth](../STORAGE.md) for configuration and limitations. Keep databases local.

To rebuild from the committed checkout, run `bash alpine-media/build.sh` with rootless Podman, Bash, GNU tar, Git, curl, OpenSSL, Node 24, npm and Yarn Classic. The build script uses a temporary Alpine compiler container. The final image starts the application directly.

## Custom S3 trust roots

The native S3 client reads the first nonempty path in `AWS_CA_BUNDLE`,
`SSL_CERT_FILE`, then `CURL_CA_BUNDLE`. Point it at a readable PEM file
containing the issuing CA certificates. Mount the file read-only and restart
after rotation. Without an override the client uses the system trust store.
TLS certificate and hostname verification stay enabled.
