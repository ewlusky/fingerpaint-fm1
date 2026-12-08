#!/bin/sh
# SPDX-License-Identifier: MIT
# release.sh [X.Y]: FINGERPAINT's FM-1 package in fm1/out/ (without X.Y: the version fm1/build.sh names).
# The hub's shared workflow runs it from a version tag (.github/workflows/release.yml) and ci.yml runs it on every
# push, so a release is built the way every check was. Everything is fetched pinned and checked by hash: fm1-base and
# felucca-bsp at the commits fm1/build.sh pins, then from fm1-base's tools/toolchain.lock JieLi's toolchain, the three
# files of the JieLi AC79 SDK, uv and Python with Pillow. These are the steps of the package job in ewlusky/fingerpaint,
# so the package is the one built and tested there. If JieLi's server or gitee.com can't be reached, it builds with
# the toolchain the hub's workflow provides ($JIELI_TOOLCHAIN, $AC79_SDK).
set -e
cd "$(dirname "$0")"
[ -z "$1" ] || export FINGERPAINT_FM1_VERSION="$1"
sh fm1/build.sh prepare
T=fm1/work/fm1-base/tools/setup_toolchain.sh
sudo -n apt-get install -y -qq libfribidi0 >/dev/null 2>&1 || echo "release.sh: libfribidi0 not installed (the font's text shaping)"
$T --only uv,python
if $T --only jieli,ac79-sdk; then
    unset JIELI_TOOLCHAIN AC79_SDK
elif [ -n "${JIELI_TOOLCHAIN:-}" ] && [ -n "${AC79_SDK:-}" ]; then
    echo "release.sh: the pinned toolchain could not be fetched; building with the workflow's ($JIELI_TOOLCHAIN)"
else
    exit 1
fi
sh fm1/build.sh package
