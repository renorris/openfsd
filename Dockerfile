# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# openfsd: one static C binary (FSD + web + SQLite) in one container. Releases
# are published as ghcr.io/renorris/openfsd:2 (tools/image-tags.sh has the
# tags); docker-compose.yml runs it, and upgrades an older openfsd. By hand:
#   docker run -p 6810:6810/udp -p 8000:8000 -v openfsd:/data ghcr.io/renorris/openfsd:2
# v2 clients connect over UDP 6810 with the join link the server logs (and
# shows on the web overview). Plaintext FSD is off in the container (it
# listens on the container's own loopback) unless its accounts came from an
# older openfsd. Connecting that way is officially unsupported: passwords and
# traffic cross the network unencrypted (docs/v2-server.md). It is opened with
# -e OPENFSD_FSD_LEGACY=:6809 -p 6809:6809.
# The first start logs the administrator password once (docker logs).
#
# Base image pinned by digest (alpine 3.21.10, multi-arch index). To update:
# pull the new tag and copy its index digest from `podman manifest inspect` /
# `docker buildx imagetools inspect`.
ARG ALPINE=docker.io/library/alpine:3.21@sha256:bc21487101ae47172509130ee1092cc273a831968d64b617776d1f69c81e42ab
ARG BINARY=build

# Only builds: somebody is waiting for a server here. The workflows run the
# tests, on this Alpine too.
FROM ${ALPINE} AS build
RUN apk add --no-cache build-base
WORKDIR /src
COPY Makefile ./
COPY src ./src
COPY locale ./locale
COPY third_party ./third_party
COPY tools ./tools
ARG VERSION=docker
RUN make -j"$(nproc)" VERSION="$VERSION" LDFLAGS=-static openfsd

# The release workflow has built the binary already: it puts it
# here and builds with --build-arg BINARY=prebuilt. (Makefile is named so that
# the step also works without a binary, for builders that run every stage.)
FROM ${ALPINE} AS prebuilt
COPY Makefile openfsd* /src/

FROM ${BINARY} AS binary

# Runtime: busybox (for the health check), curl (the server runs it to fetch
# weather reports) and the binary; no compiler.
FROM ${ALPINE}
LABEL org.opencontainers.image.source=https://github.com/renorris/openfsd \
      org.opencontainers.image.description="openfsd: a server for flight simulator pilots and controllers" \
      org.opencontainers.image.licenses=MIT
RUN apk add --no-cache curl \
    && adduser -D -H -h /data -s /sbin/nologin -u 10001 openfsd \
    && mkdir -p /data && chown 10001:10001 /data && chmod 0700 /data
COPY --from=binary /src/openfsd /usr/local/bin/openfsd
# Only /data is written (SQLite and its WAL), so the root filesystem can be
# mounted read-only; give SQLite a writable /tmp (tmpfs) when doing so.
USER 10001:10001
WORKDIR /data
VOLUME /data
# The v2 key is created beside the database: /data/openfsd-v2.key. The listen
# addresses keep the server's defaults (website :8000, v2 :6810), so an older
# server's LISTEN_ADDR or FSD_LISTEN_ADDRS still counts when they are not set.
ENV OPENFSD_DB=/data/openfsd.db
EXPOSE 6810/udp 8000 6809
# /healthz answers from the event loop: no answer within 3 s, twice, means
# the loop is stuck. (/readyz is for load balancers; see docs/operations.md.)
# Each check starts a process in the container, which costs more than an empty
# server does. So it asks seldom, and asks a second time by itself: a stuck
# server is noticed within 40 s, as with three checks 10 s apart.
HEALTHCHECK --interval=30s --timeout=10s --start-period=10s --retries=1 \
    CMD a=${OPENFSD_HTTP_ADDR:-${LISTEN_ADDR:-:8000}}; u="http://127.0.0.1:${a##*:}/healthz"; \
        wget -q -T 3 -O /dev/null "$u" || { sleep 1; wget -q -T 3 -O /dev/null "$u"; } || exit 1
# SIGTERM drains for up to 5 s (--shutdown-grace-ms); docker waits 10 s.
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/openfsd"]
