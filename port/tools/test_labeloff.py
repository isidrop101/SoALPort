#!/usr/bin/env python3
"""labeloff.py: a local bound to the ADDRESS of a label (`s = (const char*)&label;`) resolves."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import labeloff
f = labeloff.ROOT / "src/game/field/player/fld_player_actions.c"
sites, bad = labeloff.lbloff_sites([f])
assert not bad, bad
assert any(lb == "fldPlProbeZeroVec" for _, _, lb, _ in sites), sites
print("OK: labeloff binds `&label`")
