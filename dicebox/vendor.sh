#!/bin/sh
# dicebox: put the library into a firmware's folder: the four headers, their sums, and the check that holds them.
#   sh dicebox/vendor.sh <folder>       e.g. fm1/app here, or ../megamloop/fmloop/app, ../pikovibe/fm1/app
# SPDX-License-Identifier: MIT - Copyright (c) 2026 Evan (ewlusky).
set -e
D="${1:?usage: sh dicebox/vendor.sh <folder>}"
HERE="$(cd "$(dirname "$0")" && pwd)"
cp "$HERE"/db_dice.h "$HERE"/db_ear.h "$HERE"/db_harm.h "$HERE"/db_form.h "$HERE"/dicebox.sums "$D/"
cat > "$D/dicebox-check.sh" <<'EOT'
#!/bin/sh
# Are this folder's dicebox headers the library as it is? (They are copies: change them in ewlusky/fingerpaint
# dicebox/, run its bench, then sh dicebox/vendor.sh here.) Run from anywhere.
cd "$(dirname "$0")" && grep -v '^#' dicebox.sums | sha256sum -c --quiet - && echo "dicebox: $(sed -n 's/^# dicebox //p' dicebox.sums), copies intact"
EOT
echo "dicebox -> $D"
