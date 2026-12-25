"""Prepare the plain PowerPC executable from the standalone EU 01.01 disc."""

from pathlib import Path
import os
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "Apple/Translation"))
from inputs import fingerprint, metadata

DISC_FINGERPRINT = "e97219d4991b89d3b053a993b75b04c68c04eb544ceaa61bc800e4d52c2f0f9f"


def validate_disc(disc):
    game = disc / "PS3_GAME"
    elf = game / "USRDIR/EBOOT.elf"
    if metadata(game / "PARAM.SFO") != {"TITLE_ID": "BCES00081", "APP_VER": "01.01"}:
        sys.exit("Expected the standalone EU 01.01 disc")
    if not (game / "USRDIR/data_ps3.psarc").is_file():
        sys.exit("Base disc archive is missing")
    if not elf.is_file() or fingerprint(elf) != DISC_FINGERPRINT:
        sys.exit("Expected the matching EU 01.01 PowerPC ELF beside the disc files")
    return elf


def prepare(work, disc, jobs):
    disc_elf = validate_disc(disc)
    work.mkdir(parents=True, mode=0o700, exist_ok=True)
    elf = work / "EBOOT.elf"
    if elf.exists():
        if fingerprint(elf) != DISC_FINGERPRINT:
            sys.exit(f"Conflicting executable in {work}")
    else:
        shutil.copyfile(disc_elf, elf)
    ppu, spu = work / "ppu", work / "spu"
    ppu.mkdir(exist_ok=True)
    spu.mkdir(exist_ok=True)
    # The disc has its own function addresses. Translate without the 1.29 hooks.
    subprocess.run([root / "build/ppurecomp", elf, ppu, "--jobs", jobs], check=True)
    subprocess.run([sys.executable, root / "upstream/tools/nidgen.py", ppu / "ppu_table.cpp",
                    root / "upstream/tools/names.txt", work / "nid_names.inc"], check=True)
    subprocess.run([sys.executable, root / "upstream/tools/spurecomp/spurecomp.py",
                    elf, spu, "--jobs", jobs], check=True)
    subprocess.run([sys.executable, root / "Apple/Translation/guards.py",
                    work / "Guards.cpp", "--no-hooks"], check=True)
    stage_host_services(work)


def stage_host_services(work):
    source = Path(os.environ.get(
        "K2X_MAC_SOURCE", root / "build/deps/K2XMac",
    ))
    revision = "1b690992bf2845c47cbbd1fb31847c67f9289f76"

    def read(path):
        return subprocess.check_output(
            ["git", "-C", str(source), "show", f"{revision}:runtime/src/{path}"],
        )

    font = read("font.cpp").decode().replace('#include "hle.h"', '#include "hle.h"\n#include "Host.h"')
    # The local memory API calls this operation mapGuest.
    (work / "Font.cpp").write_text(font.replace("mem_commit(ARENA", "mapGuest(ARENA"))
    for name in ("savedata.cpp", "save_store.cpp", "save_store.h", "macos/storage.cpp",
                 "audio_out.h", "jump.cpp", "trophy.cpp", "trophy.h", "trophy_store.h",
                 "macos/switch.S"):
        (work / Path(name).name).write_bytes(read(name))
    fiber = read("fiber.cpp").decode()
    # This checkout uses the older PPU headers without K2XMac's FPCR helper.
    fiber = fiber.replace("frame[20] = kz::arm::fpcr();",
                          'asm volatile("mrs %0, fpcr" : "=r"(frame[20]));')
    (work / "fiber.cpp").write_text(fiber)
    mixer = read("audio.cpp").decode()
    mixer = mixer.replace('#include "audio_out.h"', '#include "audio_out.h"\n#include "AudioStartup.h"')
    # Keep the audio Port constructor distinct from the SPURS Port constructor
    # when both services are linked into one executable.
    mixer = mixer.replace('struct Port {', 'namespace {\nstruct Port {', 1)
    mixer = mixer.replace('double power[BUS]; };',
                          'double power[BUS]; AudioStartupTrace startup; };\n}')
    mixer = mixer.replace('float step = (p.level - p.now) / BLOCK;',
                          'float step = (p.level - p.now) / BLOCK;\n'
                          '            p.startup.observe(int(&p - ports), b, s, p.ch * BLOCK * 4);')
    mixer = mixer.replace('p->run = true; kz_log("audio port %u runs"',
                          'p->startup = {}; p->run = true; kz_log("audio port %u runs"')
    (work / "audio.cpp").write_text(mixer)
    audio = read("macos/audio_out.cpp").decode()
    audio = audio.replace("#include <CoreAudio/CoreAudio.h>",
                          "#include <TargetConditionals.h>\n#if !TARGET_OS_IOS\n"
                          "#include <CoreAudio/CoreAudio.h>\n#endif")
    audio = audio.replace("int query_default_channels() {",
                          "int query_default_channels() {\n#if TARGET_OS_IOS\n    return 2;\n#else")
    audio = audio.replace("return total >= 8 ? 8 : total >= 6 ? 6 : 2;\n}",
                          "return total >= 8 ? 8 : total >= 6 ? 6 : 2;\n#endif\n}")
    audio = audio.replace("        desc.componentSubType = kAudioUnitSubType_DefaultOutput;",
                          """#if TARGET_OS_IOS
        desc.componentSubType = kAudioUnitSubType_RemoteIO;
#else
        desc.componentSubType = kAudioUnitSubType_DefaultOutput;
#endif""")
    (work / "audio_out.cpp").write_text(audio)
    for name in ("h264.cpp", "h264.h", "ac3.cpp", "ac3.h", "macos/decoders.cpp"):
        (work / Path(name).name).write_bytes(read(name))
    codecs = read("codecs.cpp").decode().replace('#include "services.h"',
                                                '#include "services.h"\n#include "Host.h"')
    codecs = codecs.replace("#ifdef KZ_HEADLESS", "#ifdef __APPLE__")
    codecs = codecs.replace("return native_descriptor(codec_thread);",
                            "return installNativeCallback(svc_alloc(8, 8), codec_thread);")
    old_start = 'thread_start(thread_new(desc, c->id, 1001, 0x10000, video ? "movie video" : "movie sound", false)); RET(OK);'
    if old_start not in codecs:
        raise ValueError("Review decoder worker registration for the K2XMac revision")
    codecs = codecs.replace(old_start, """GuestFrame frame(ctx, 16);
    PPUContext worker{};
    worker.r[3] = frame.at;
    worker.r[4] = desc;
    worker.r[5] = c->id;
    worker.r[7] = 0x10000;
    RET(createWorker(worker, g_mem));""")
    (work / "codecs.cpp").write_text(codecs)
    sysutil = read("sysutil.cpp").decode()
    heap_start = sysutil.index("// ---- heaps of the system C library")
    heap_end = sysutil.index("// ---- cellRtc", heap_start)
    (work / "LibcHeap.cpp").write_text(
        '#include "services.h"\n#include <algorithm>\n#include <map>\n#include <mutex>\n'
        + sysutil[heap_start:heap_end]
    )


if __name__ == "__main__":
    prepare(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), sys.argv[3])
