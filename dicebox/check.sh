#!/bin/sh
# dicebox: are the copies a firmware carries the library as it is? Run from the top of a repository.
#   sh dicebox/check.sh <folder>        (in ewlusky/fingerpaint) the folder's db_*.h against dicebox/ itself
#   sh <folder>/dicebox-check.sh        (in the other repositories) the folder's db_*.h against its dicebox.sums
# Either way: a copy edited where it was put fails, and so does one that is missing. Change dicebox in
# ewlusky/fingerpaint dicebox/, run its bench (sh dicebox/test.sh), then copy the four headers and dicebox.sums to
# every firmware (sh dicebox/vendor.sh <folder>). SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
set -e
D="${1:?usage: sh dicebox/check.sh <folder with the db_*.h copies>}"
HERE="$(cd "$(dirname "$0")" && pwd)"
for f in db_dice.h db_ear.h db_harm.h db_form.h; do
  cmp -s "$HERE/$f" "$D/$f" || { echo "dicebox: $D/$f is not dicebox/$f (edit dicebox/, then sh dicebox/vendor.sh $D)"; exit 1; }
done
cmp -s "$HERE/dicebox.sums" "$D/dicebox.sums" || { echo "dicebox: $D/dicebox.sums is stale"; exit 1; }
echo "dicebox: $D carries dicebox $(sed -n 's/^# dicebox //p' "$HERE/dicebox.sums")"
