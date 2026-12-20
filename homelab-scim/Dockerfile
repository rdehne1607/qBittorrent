# Build the current fork with alpine-media/build.sh localhost/homelab/qbittorrent:scim-base first.
# Build with docker build -f homelab-scim/Dockerfile homelab-scim
FROM alpine:3.23 AS cpp
RUN apk add --no-cache g++ curl bash ca-certificates
WORKDIR /src
COPY compile.sh model.cpp listener.cpp test.cpp ./
RUN bash compile.sh /out
FROM localhost/homelab/qbittorrent:scim-base
COPY --from=cpp /out/directory.so /opt/scim/directory.so
