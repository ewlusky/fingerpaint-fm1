#!/bin/sh
# dicebox's bench, and its sums: sh dicebox/test.sh. It fails if a check fails or if dicebox.sums is not the headers'
# (after a change: sh dicebox/test.sh sums, then vendor). SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
CC="${CC:-cc}"
$CC -std=c99 -O2 -Wall -Wextra -Werror -o /tmp/dbtest "$HERE/test/dbtest.c" -lm
/tmp/dbtest
cd "$HERE"
V="$(sed -n 's/^#define DICEBOX_VERSION "\(.*\)"/\1/p' db_dice.h)"
new="$(printf '# dicebox %s\n' "$V"; sha256sum db_dice.h db_ear.h db_harm.h db_form.h)"
if [ "$1" = "sums" ]; then printf '%s\n' "$new" > dicebox.sums; echo "dicebox.sums written ($V)"; exit 0; fi
[ "$new" = "$(cat dicebox.sums 2>/dev/null)" ] || { echo "dicebox.sums is stale: sh dicebox/test.sh sums"; exit 1; }
echo "dicebox $V: sums current"
