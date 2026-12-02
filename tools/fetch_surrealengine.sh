#!/bin/sh
# Downloads SurrealEngine at the commit this project is built against into third_party/SurrealEngine.
# The recompiled build only needs its bundled OpenAL Soft; --patch also applies our changes, for the
# earlier SurrealEngine port.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIR="$ROOT/third_party/SurrealEngine"
COMMIT=4e693679f91500b7de7597bd9fd2abd1dd3b2ed7
if [ -d "$DIR/.git" ]; then
  echo "$DIR already exists, leaving it as it is"
  exit 0
fi
git clone https://github.com/dpjudas/SurrealEngine.git "$DIR"
git -C "$DIR" checkout -q "$COMMIT"
if [ "$1" = "--patch" ]; then
  git -C "$DIR" apply "$ROOT/patches/surrealengine.patch"
fi
