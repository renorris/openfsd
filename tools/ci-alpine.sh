#!/bin/sh
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# Run a command on a CI machine in the Alpine Linux that the released server is
# built in, with a C compiler and this tree as the current directory:
#
#   tools/ci-alpine.sh COMMAND
#
# COMMAND is for `sh -eu`; it sees VERSION, ARCH and KIND of the environment. The
# image is the Dockerfile's, by its digest. It comes from AWS's mirror of Docker
# Hub's official images first, since Docker Hub turns away the runners' anonymous
# pulls at times.
set -eu
[ $# = 1 ] || { echo "usage: tools/ci-alpine.sh COMMAND" >&2; exit 2; }
cd "$(dirname "$0")/.."
digest=$(sed -n 's/^ARG ALPINE=.*@\(sha256:[0-9a-f]*\)$/\1/p' Dockerfile)
[ -n "$digest" ] || { echo "ci-alpine: the Dockerfile names no digest" >&2; exit 1; }
image=
for i in 1 2 3 4 5; do
    for reg in public.ecr.aws/docker/library docker.io/library; do
        if docker pull -q "$reg/alpine@$digest"; then
            image=$reg/alpine@$digest
            break 2
        fi
    done
    sleep $((i * 10))
done
[ -n "$image" ] || { echo "ci-alpine: no image after 5 tries" >&2; exit 1; }
exec docker run --rm -v "$PWD:/src" -w /src -e VERSION -e ARCH -e KIND "$image" sh -euc "
apk add --no-cache build-base tar gzip >/dev/null
$1"
