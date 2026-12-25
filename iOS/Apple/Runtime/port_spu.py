"""Generate the macOS SPU runtime from the local upstream checkout."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sources = Path(sys.argv[1])
target = Path(sys.argv[2])
patch = Path(__file__).with_name("SpuMac.patch")
files = ("spu.cpp", "spurs.cpp", "spurs.h", "spurs_sync.cpp")
target.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=target) as temporary:
    staging = Path(temporary)
    for name in files:
        shutil.copyfile(sources / name, staging / name)
    subprocess.run(
        ["/usr/bin/patch", "-f", "-F", "0", "-p1", "-i", str(patch.resolve())],
        cwd=staging,
        check=True,
    )
    for name in files:
        (staging / name).replace(target / name)
