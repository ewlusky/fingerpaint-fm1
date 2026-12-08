#!/bin/sh
# Are this folder's dicebox headers the library as it is? (They are copies: change them in ewlusky/fingerpaint
# dicebox/, run its bench, then sh dicebox/vendor.sh here.) Run from anywhere.
cd "$(dirname "$0")" && grep -v '^#' dicebox.sums | sha256sum -c --quiet - && echo "dicebox: $(sed -n 's/^# dicebox //p' dicebox.sums), copies intact"
