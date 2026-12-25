"""Reproduce the failed fragment tiles from one complete Stage 6 shader log."""
import os
from pathlib import Path
import re
import sys

log = Path(sys.argv[1]).read_text()
ids = re.findall(r'^fragment program ([0-9a-f]{16}) ', log, re.M)
summary = re.findall(r'^fragment programs: 2723 run, (\d+) wrong;', log, re.M)
if (summary != [str(len(ids))] or len(set(ids)) != len(ids)
        or log.count("vertex programs: 906 run, 0 wrong;") != 1):
    sys.exit("Replay needs a single complete run with all vertex tests passing and every failed fragment ID listed")
if not ids:
    sys.exit(0)
scene = Path(__file__).resolve().parents[2] / "build/rsx/scene"
os.chdir(sys.argv[2])
os.environ.update(QUIET="1", KZ_NO_EDS="1")
os.execv(scene, [str(scene), "--replay", "gamedata/shaders/programs.bin", *ids])
