#!/bin/sh
# Build the stack PCB: generate (every track is drawn by gen_board.py, no autorouter), DRC, fab files.
# Needs KiCad 7 (pcbnew Python and kicad-cli).
set -e
cd "$(dirname "$0")"
B=${1:-build}
mkdir -p "$B"
python3 gen_board.py dc-picolink-stack.kicad_pcb
# board rules live in the project file in KiCad 7: 0.15 mm minimum (the socket's own pattern), 0.6 mm text
python3 - <<'PY'
import json, os
f = "dc-picolink-stack.kicad_pro"
d = json.load(open(f)) if os.path.exists(f) else {"board": {"design_settings": {"rules": {}}}, "meta": {"filename": f, "version": 1}}
r = d.setdefault("board", {}).setdefault("design_settings", {}).setdefault("rules", {})
r.update({"min_clearance": 0.15, "min_text_height": 0.6, "min_copper_edge_clearance": 0.3,
          "min_track_width": 0.2, "min_via_diameter": 0.6, "min_through_hole_diameter": 0.3})
json.dump(d, open(f, "w"), indent=2)
PY
python3 -c "import sys,pcbnew; pcbnew.WriteDRCReport(pcbnew.LoadBoard(sys.argv[1]), sys.argv[2], pcbnew.EDA_UNITS_MILLIMETRES, True)" dc-picolink-stack.kicad_pcb "$B/drc.rpt"
grep -E '^\*\* Found' "$B/drc.rpt"
# fail on anything but the library-path notes (the footprints are embedded in the board)
if grep -E '^\[' "$B/drc.rpt" | grep -qv lib_footprint; then echo "DRC errors: see $B/drc.rpt"; exit 1; fi
grep -q '^\*\* Found 0 unconnected' "$B/drc.rpt" || { echo "unconnected pads: see $B/drc.rpt"; exit 1; }
# fab files: Gerbers + drill (zip for JLCPCB/PCBWay etc.), pictures
F="$B/fab"; rm -rf "$F"; mkdir -p "$F"
kicad-cli pcb export gerbers -o "$F/" --layers F.Cu,B.Cu,F.Mask,B.Mask,F.SilkS,B.SilkS,F.Paste,B.Paste,Edge.Cuts --no-x2 --subtract-soldermask dc-picolink-stack.kicad_pcb >/dev/null
kicad-cli pcb export drill -o "$F/" --format excellon --excellon-separate-th --generate-map --map-format gerberx2 dc-picolink-stack.kicad_pcb >/dev/null
(cd "$F" && zip -q ../dc-picolink-stack-gerbers.zip *)
for side in F B; do
  m=""; [ $side = B ] && m=--mirror
  kicad-cli pcb export svg --layers $side.Cu,$side.Mask,$side.SilkS,Edge.Cuts --exclude-drawing-sheet --page-size-mode 2 $m -o "$B/$side.svg" dc-picolink-stack.kicad_pcb >/dev/null
done
echo "fab: $B/dc-picolink-stack-gerbers.zip"
