# openfsd: one static C binary (FSD + web + SQLite) in one container.
#   docker build -t openfsd .
#   docker run -p 6809:6809 -p 8000:8000 -v openfsd:/data openfsd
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
ENV OPENFSD_DB=/data/openfsd.db OPENFSD_FSD_ADDR=:6809 OPENFSD_HTTP_ADDR=:8000
EXPOSE 6809 8000
HEALTHCHECK --interval=30s --timeout=5s --start-period=10s --retries=3 \
    CMD wget -q -O /dev/null "http://127.0.0.1:${OPENFSD_HTTP_ADDR##*:}/api/v1/data/status.json" || exit 1
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/openfsd"]
