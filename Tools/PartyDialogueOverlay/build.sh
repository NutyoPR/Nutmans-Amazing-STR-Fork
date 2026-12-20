#!/usr/bin/env bash
# Builds GameFiles/Skyrim/Interface/STR_PartyDialogue.swf from STR_PartyDialogue.as: an empty SWF 8 movie with one
# frame, then FFDec (github.com/jindrapetrik/jpexs-decompiler) compiles the script into frame 1.
#
#   FFDEC="java -jar <ffdec.jar>" Tools/PartyDialogueOverlay/build.sh
set -euo pipefail
: "${FFDEC:?command that runs FFDec}"

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

python3 -I - "$work/empty.swf" <<'PY'
import struct, sys
def tag(code, body=b""):
    return struct.pack("<H", (code << 6) | len(body)) + body
# Frame RECT with 0-bit fields, 30 fps, one frame; FileAttributes (no AS3), an empty DoAction, ShowFrame, End.
body = b"\x00" + struct.pack("<HH", 30 << 8, 1) + tag(69, struct.pack("<I", 0)) + tag(12, b"\x00") + tag(1) + tag(0)
open(sys.argv[1], "wb").write(b"FWS" + bytes([8]) + struct.pack("<I", 8 + len(body)) + body)
PY

mkdir -p "$work/scripts/frame_1"
cp "$here/STR_PartyDialogue.as" "$work/scripts/frame_1/DoAction.as"
mkdir -p "$root/GameFiles/Skyrim/Interface"
$FFDEC -importScript "$work/empty.swf" "$root/GameFiles/Skyrim/Interface/STR_PartyDialogue.swf" "$work/scripts"
echo "wrote GameFiles/Skyrim/Interface/STR_PartyDialogue.swf"
