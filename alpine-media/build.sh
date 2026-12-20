#!/bin/bash
# Run from a clean clone with rootless Podman. Only committed source is built.
set -euo pipefail
cd "$(dirname "$0")/.."
app=qBittorrent
tag=${1:-localhost/${app,,}:media-alpine}
test "$(podman info --format '{{.Host.Security.Rootless}}')" = true
stage=$(mktemp -d)
builder=compile-${app,,}-$(openssl rand -hex 6)
cleanup(){
    podman rm --force --time 1 "$builder" >/dev/null 2>&1 || true
    rm -rf -- "$stage"
}
trap cleanup EXIT
mkdir -p "$stage/source" "$stage/image/app"
git archive HEAD | tar xf - -C "$stage/source"
cd "$stage/source"
out=$stage/image/app
export NG_CLI_ANALYTICS=false NG_BUILD_MAX_WORKERS=3 NODE_OPTIONS=--max-old-space-size=6144
case $app in
    Ombi) (cd src/Ombi/ClientApp; yarn install --frozen-lockfile --non-interactive; npm run build);;
    Bazarr) (cd frontend; npm ci --no-audit --no-fund; npm run build);;
    Radarr|Sonarr|Readarr|Lidarr)
        yarn install --frozen-lockfile --ignore-engines --ignore-scripts --non-interactive
        if [[ $app == Sonarr ]];then npm run build;else ./node_modules/.bin/webpack --config ./frontend/build/webpack.config.js --env production;fi;;
esac
podman build -f alpine-media/Builder -t "localhost/$builder" alpine-media
podman run -d --name "$builder" --user=1000:1000 -e HOME=/tmp -e APP="$app" --cap-drop=all --security-opt=no-new-privileges -w /tmp "localhost/$builder" sleep infinity
tar --exclude=node_modules --exclude=_output --exclude=./src/Ombi/ClientApp/dist --exclude=./frontend/build -cf - . |
    podman exec -i "$builder" sh -ec 'mkdir "$APP"; tar xf - -C "$APP"'
if [[ $app == qBittorrent ]];then
    curl -fsSL https://codeload.github.com/jpbarrette/curlpp/tar.gz/refs/tags/v0.8.1 -o "$stage/curlpp.tar.gz"
    curl -fsSL https://codeload.github.com/minio/minio-cpp/tar.gz/refs/tags/v0.4.0 -o "$stage/minio.tar.gz"
    (cd "$stage";echo '97e3819bdcffc3e4047b6ac57ca14e04af85380bd93afe314bee9dd5c7f46a0a  curlpp.tar.gz
31cca03d32a3a27955d21764e3719097895f243f3b3add932f3c207758624eda  minio.tar.gz' | sha256sum -c -)
    for f in "$stage"/*.tar.gz;do podman exec -i "$builder" tar xzf - <"$f";done
fi
podman exec -i "$builder" sh <alpine-media/compile.sh
case $app in
    qBittorrent)
        podman exec "$builder" sh -ec 'strip build/qbittorrent-nox;cd build;tar cf - qbittorrent-nox' | tar xf - -C "$out"
        podman exec "$builder" sh -ec 'cd /tmp/pkg;tar cf - lib' | tar xf - -C "$out";;
    Bazarr|sabnzbd)
        podman exec "$builder" tar cf - venv "$app" | tar xf - -C "$out"
        if [[ $app == Bazarr ]];then cp -a frontend/build "$out/Bazarr/frontend/";fi;;
    Ombi)
        podman exec "$builder" tar cf - -C Ombi/src/Ombi/bin/Release/net10.0 . | tar xf - -C "$out"
        mkdir -p "$out/ClientApp/dist"
        cp -a src/Ombi/ClientApp/dist/browser "$out/ClientApp/dist/";;
    *)
        podman exec "$builder" tar cf - -C "$app/_output/net10.0" . | tar xf - -C "$out"
        cp -a _output/UI "$out/";;
esac
for f in LICENSE* COPYING*;do if [[ -f $f ]];then cp "$f" "$out/";fi;done
podman build -f alpine-media/Containerfile -t "$tag" "$stage/image"
