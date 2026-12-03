#!/bin/sh
# Copies a game's files (gamedata/<game>) to a connected Android device or emulator, where the app looks
# for them: Android/data/<app>/files/Games/<game>/Game on its shared storage.
# Usage: platform/android/push_game.sh <game> [app id]
#   app id: local.recast.app for the combined app, the game's own (local.recast.<game>) for its
#   single-game app; without one, the game's own app if it's installed, otherwise the combined app
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
APP="$2"
if [ -z "$APP" ]; then
  if adb shell pm list packages "$BUNDLE_ID" | grep -qx "package:$BUNDLE_ID"; then APP="$BUNDLE_ID"; else APP=local.recast.app; fi
fi
DEST="/sdcard/Android/data/$APP/files/Games/$GAME_ID/Game"
adb shell mkdir -p "$DEST"
adb push "$GAME_DATA/." "$DEST/"
# Files adb creates belong to its own user, so make them readable to the app (copies made through a file
# manager or over USB belong to the app already).
adb shell chmod -R a+rX "/sdcard/Android/data/$APP/files/Games"
echo "copied $GAME_ID to $DEST"
