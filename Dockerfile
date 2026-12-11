# openfsd: one static-ish C binary (FSD + web + SQLite) in one container.
#   docker build -t openfsd .
#   docker run -p 6809:6809 -p 8000:8000 -v openfsd:/data openfsd
FROM alpine:3.21 AS build
RUN apk add --no-cache build-base git
WORKDIR /src
COPY Makefile ./
COPY src ./src
COPY third_party ./third_party
COPY tests ./tests
ARG VERSION=docker
RUN make VERSION=$VERSION LDFLAGS=-static && make VERSION=$VERSION test

FROM alpine:3.21
RUN adduser -D -H -u 10001 openfsd && mkdir /data && chown openfsd /data
COPY --from=build /src/openfsd /usr/local/bin/openfsd
USER openfsd
VOLUME /data
ENV OPENFSD_DB=/data/openfsd.db OPENFSD_FSD_ADDR=:6809 OPENFSD_HTTP_ADDR=:8000
EXPOSE 6809 8000
ENTRYPOINT ["/usr/local/bin/openfsd"]
