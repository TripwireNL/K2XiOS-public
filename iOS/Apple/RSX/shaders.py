from pathlib import Path
import struct
import subprocess

gpu = Path(__file__).resolve().parents[2] / "upstream/runtime/src/gpu/glsl"
with open("util_shaders.inc", "w") as output:
    for source in sorted(gpu.iterdir()):
        if source.suffix not in (".vert", ".frag", ".comp"):
            continue
        subprocess.run(["glslangValidator", "--target-env", "vulkan1.1", "-o", "helper.spv", source], check=True)
        words = struct.iter_unpack("<I", Path("helper.spv").read_bytes())
        name = source.name.replace(".", "_")
        print("static const uint32_t", name, "[] = {", ",".join(hex(w) for w, in words), "};", file=output)
