#!/bin/sh
# find_sdk.sh -- macOS only. Prints the path of an SDK the linker can use,
# or nothing if the default toolchain already links.
#
# Background: when the Command Line Tools SDK is newer than ld, linking
# fails with "tapi error: malformed file ... unknown architecture". An older
# SDK that is still installed usually works. See README, Troubleshooting.
[ "$(uname)" = Darwin ] || exit 0
[ -n "${SDKROOT:-}" ] && { echo "$SDKROOT"; exit 0; }
tmp=$(mktemp -d) || exit 0
printf 'int main(){return 0;}\n' > "$tmp/t.c"
if cc "$tmp/t.c" -o "$tmp/t" >/dev/null 2>&1; then rm -rf "$tmp"; exit 0; fi
for sdk in $(ls -d /Library/Developer/CommandLineTools/SDKs/MacOSX*.*.sdk 2>/dev/null | sort -rV); do
  if cc -isysroot "$sdk" "$tmp/t.c" -o "$tmp/t" >/dev/null 2>&1; then echo "$sdk"; break; fi
done
rm -rf "$tmp"
exit 0
