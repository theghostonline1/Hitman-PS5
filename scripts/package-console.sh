#!/bin/sh
# Release build for the PS5-only setup: both console payloads and the complete source.
#
#   scripts/package-console.sh <version>      output in dist/
#
#   hitman-server-<version>.elf   game patch + proxy (hitman-server)
#   hitman-qjs-<version>.elf      Peacock running on the console (QuickJS, Peacock bundle built in)
#   hitman-ps5-src-<version>.zip  everything both are built from: this repository and the
#                                 modified Peacock (AGPL-3.0) under upstream/Peacock
#
# Needs a current Peacock build (upstream/Peacock: yarn install && yarn build) and a committed
# upstream/Peacock tree, since the source zip is made from its HEAD.
set -eu

VERSION="${1:?usage: $0 <version>}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/upstream/Peacock"
DIST="$ROOT/dist"
NAME="hitman-ps5-src-$VERSION"

[ -f "$SRC/chunk0.js" ] || { echo "no Peacock build: cd upstream/Peacock && yarn install && yarn build"; exit 1; }
[ -z "$(git -C "$SRC" status --porcelain --untracked-files=no)" ] || { echo "upstream/Peacock has uncommitted changes: commit them and rebuild"; exit 1; }
for v in HS_VERSION:src/hs.h HQ_VERSION:src/qjs_main.c; do
  have=$(sed -n "s/^#define ${v%%:*} \"\\(.*\\)\"/\\1/p" "$ROOT/server/${v#*:}")
  [ "$have" = "$VERSION" ] || { echo "${v%%:*} in server/${v#*:} is $have, not $VERSION"; exit 1; }
done

mkdir -p "$DIST"
make -C "$ROOT/server" -B hitman-server.elf hitman-qjs.elf > "$DIST/build-$VERSION.log" 2>&1 || { tail -20 "$DIST/build-$VERSION.log"; exit 1; }
cp "$ROOT/server/hitman-server.elf" "$DIST/hitman-server-$VERSION.elf"
cp "$ROOT/server/hitman-qjs.elf" "$DIST/hitman-qjs-$VERSION.elf"

# Nothing from the build machine may end up in a release (/home/runner is the SDK libraries' CI).
for f in "$DIST/hitman-server-$VERSION.elf" "$DIST/hitman-qjs-$VERSION.elf"; do
  if strings -a "$f" | grep -E "/Users/|/home/[a-qs-z]|/home/r[a-tv-z]|$(id -un)" > /dev/null; then
    echo "$f contains build machine paths:"; strings -a "$f" | grep -E "/Users/|/home/[a-qs-z]|/home/r[a-tv-z]|$(id -un)" | sort -u | head; exit 1
  fi
done

# Source: the files of this repository that go public, plus Peacock at the same commit as the build.
tmp="$(mktemp -d)"
out="$tmp/$NAME"
mkdir -p "$out/upstream"
git -C "$ROOT" ls-files -z -- LICENSE README.md .gitignore scripts/package-console.sh \
    server/.gitignore server/Makefile server/config.ini.example server/QUICKJS-CHANGES.md server/db \
    server/src server/js server/tools server/third_party |
  (cd "$ROOT" && xargs -0 tar cf -) | (cd "$out" && tar xf -)
git -C "$SRC" archive --format=tar --prefix=Peacock/ HEAD | (cd "$out/upstream" && tar xf -)
# The Makefile's console address and its deploy/test targets are for the maintainer's own setup.
python3 -I - "$out/server/Makefile" <<'PY'
import re, sys
p = sys.argv[1]
out, skip = [], False
for ln in open(p).read().split("\n"):
    if re.match(r"^(PS5_HOST|PM_PORT)\s*\?=", ln) or re.match(r"^#\s+make (test|deploy)\b", ln):
        continue
    if re.match(r"^(test|stubtest|deploy|qjs-deploy|build/stub_test)\s*:", ln):
        skip = True
        continue
    if skip:
        if ln.startswith("\t"):
            continue
        skip = False
        if not ln.strip():
            continue
    out.append(ln)
s = "\n".join(out)
s = re.sub(r"\.PHONY:.*", lambda m: ".PHONY: " + " ".join(t for t in m.group(0).split()[1:] if t not in ("test", "stubtest", "deploy", "qjs-deploy")), s)
s = re.sub(r"(?m)^# (Backs up|Uploads|instance takes over|starts it; the new|payloads/local|which also has|\.\./scripts/deploy|The add-on entitlement stub).*\n", "", s)
open(p, "w").write(re.sub(r"\n{3,}", "\n\n", s))
PY
find "$tmp" -name .DS_Store -delete
rm -f "$DIST/$NAME.zip"
(cd "$tmp" && zip -qr -9 "$DIST/$NAME.zip" "$NAME")
rm -rf "$tmp"

(cd "$DIST" && shasum -a 256 "hitman-server-$VERSION.elf" "hitman-qjs-$VERSION.elf" "$NAME.zip")
