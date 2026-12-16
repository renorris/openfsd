# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# openfsd: one static C binary (FSD + web + SQLite) in one container.
#   docker build -t openfsd .
#   docker run -p 6810:6810/udp -p 8000:8000 -v openfsd:/data openfsd
# v2 clients connect over UDP 6810 with the join link the server logs (and
# shows on the web overview). Plaintext FSD is off in the container (it
# listens on the container's own loopback); to accept FSD clients over the
# network anyway, add -e OPENFSD_FSD_LEGACY=:6809 -p 6809:6809: passwords and
# traffic then cross the network unencrypted.
# The first start logs the administrator password once (docker logs).
#
# Base image pinned by digest (alpine 3.21.10, multi-arch index). To update:
# pull the new tag and copy its index digest from `podman manifest inspect` /
# `docker buildx imagetools inspect`.
ARG ALPINE=docker.io/library/alpine:3.21@sha256:bc21487101ae47172509130ee1092cc273a831968d64b617776d1f69c81e42ab

FROM ${ALPINE} AS build
RUN apk add --no-cache build-base
WORKDIR /src
COPY Makefile ./
COPY src ./src
COPY third_party ./third_party
COPY tests ./tests
COPY tools ./tools
ARG VERSION=docker
RUN make VERSION="$VERSION" LDFLAGS=-static && make VERSION="$VERSION" test

# Runtime: busybox (for the health check) and the binary; no compiler.
FROM ${ALPINE}
RUN adduser -D -H -h /data -s /sbin/nologin -u 10001 openfsd \
    && mkdir -p /data && chown 10001:10001 /data && chmod 0700 /data
COPY --from=build /src/openfsd /usr/local/bin/openfsd
# Only /data is written (SQLite and its WAL), so the root filesystem can be
# mounted read-only; give SQLite a writable /tmp (tmpfs) when doing so.
USER 10001:10001
WORKDIR /data
VOLUME /data
# The v2 key is created beside the database: /data/openfsd-v2.key.
ENV OPENFSD_DB=/data/openfsd.db OPENFSD_HTTP_ADDR=:8000 OPENFSD_V2_LISTEN=:6810
EXPOSE 6810/udp 8000
# /healthz answers from the event loop: no answer within the timeout means
# the loop is stuck. (/readyz is for load balancers; see docs/operations.md.)
HEALTHCHECK --interval=10s --timeout=3s --start-period=10s --retries=3 \
    CMD wget -q -O /dev/null "http://127.0.0.1:${OPENFSD_HTTP_ADDR##*:}/healthz" || exit 1
# SIGTERM drains for up to 5 s (--shutdown-grace-ms); docker waits 10 s.
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/openfsd"]
