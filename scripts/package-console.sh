#!/bin/sh
# Release build: both console payloads and the complete source, from a clean, committed tree.
#
#   scripts/package-console.sh <version>          the two payloads, in dist/
#   scripts/package-console.sh <version> source   the source zip and SHA256SUMS: after the console app is built and
#                                                 committed, because the app knows the payloads' checksums (sums.js)
#
#   hitman-server-<version>.elf   game patch + proxy (hitman-server)
#   hitman-qjs-<version>.elf      Peacock running on the console (QuickJS, Peacock's bundle built in)
#   hitman-ps5-src-<version>.zip  this repository at the commit they are built from, the modified
#                                 Peacock (AGPL-3.0, server/peacock) included
#
# Needs the SDK server/Makefile asks for, Node 24+ and Peacock's packages (server/peacock/PS5-CHANGES.md).
set -eu

VERSION="${1:?usage: $0 <version>}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIST="$ROOT/dist"
PEACOCK="$ROOT/server/peacock"

[ -z "$(git -C "$ROOT" status --porcelain --untracked-files=no)" ] || { echo "uncommitted changes: commit them first"; exit 1; }
if [ "${2:-}" = source ]; then
  for f in "hitman-server-$VERSION.elf" "hitman-qjs-$VERSION.elf"; do
    grep -q "$(shasum -a 256 "$DIST/$f" | cut -c1-64)" "$ROOT/app/hitman-server/sums.js" || { echo "the app doesn't know $f: build the app again"; exit 1; }
  done
  git -C "$ROOT" archive --format=zip -9 --prefix="hitman-ps5-src-$VERSION/" -o "$DIST/hitman-ps5-src-$VERSION.zip" HEAD
  (cd "$DIST" && shasum -a 256 Hitman-PS5-*.zip "hitman-server-$VERSION.elf" "hitman-qjs-$VERSION.elf" "hitman-ps5-src-$VERSION.zip" | tee "SHA256SUMS-$VERSION")
  exit 0
fi
for v in HS_VERSION:src/hs.h HQ_VERSION:src/qjs_main.c; do
  have=$(sed -n "s/^#define ${v%%:*} \"\\(.*\\)\"/\\1/p" "$ROOT/server/${v#*:}")
  [ "$have" = "$VERSION" ] || { echo "${v%%:*} in server/${v#*:} is $have, not $VERSION"; exit 1; }
done
python3 -I "$ROOT/scripts/check-peacock.py"

(cd "$PEACOCK" && node .yarn/releases/yarn-*.cjs build) > /dev/null 2>&1 || { echo "Peacock doesn't build: cd server/peacock && node .yarn/releases/yarn-*.cjs build"; exit 1; }
# Its build writes the notices of everything in the bundle: the ones in the repository have to be those.
git -C "$ROOT" diff --quiet -- server/peacock/THIRDPARTYNOTICES.txt || { echo "server/peacock/THIRDPARTYNOTICES.txt changed with this build: commit it"; exit 1; }

mkdir -p "$DIST"
make -C "$ROOT/server" -B hitman-server.elf hitman-qjs.elf > "$DIST/build-$VERSION.log" 2>&1 || { tail -20 "$DIST/build-$VERSION.log"; exit 1; }
cp "$ROOT/server/hitman-server.elf" "$DIST/hitman-server-$VERSION.elf"
cp "$ROOT/server/hitman-qjs.elf" "$DIST/hitman-qjs-$VERSION.elf"
python3 -I "$ROOT/scripts/check-firmware.py" "$DIST/hitman-server-$VERSION.elf" "$DIST/hitman-qjs-$VERSION.elf"

# Nothing from the build machine may end up in a release (/home/runner is the SDK libraries' CI).
for f in "$DIST/hitman-server-$VERSION.elf" "$DIST/hitman-qjs-$VERSION.elf"; do
  if strings -a "$f" | grep -E "/Users/|/home/[a-qs-z]|/home/r[a-tv-z]|$(id -un)" > /dev/null; then
    echo "$f contains build machine paths:"; strings -a "$f" | grep -E "/Users/|/home/[a-qs-z]|/home/r[a-tv-z]|$(id -un)" | sort -u | head; exit 1
  fi
done

(cd "$DIST" && shasum -a 256 "hitman-server-$VERSION.elf" "hitman-qjs-$VERSION.elf")
