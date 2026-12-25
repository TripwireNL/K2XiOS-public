"""Turn the private probe guards into named stops for startup tracing."""
from pathlib import Path
import sys
import re

lines = ['#include <cstdio>', '[[noreturn]] void stop(const char* name);']
for line in Path(sys.argv[1]).read_text().splitlines():
    if line.startswith('void kz_syscall(') or re.match(r'^.+\bspu_\w+\(', line):
        continue
    # Run the translated original for optional PC hooks. Preserve the
    # diagnostic stop for the engine assertion that writes to address zero.
    hook = re.match(r'PPU_FUNC\(sub_([A-F0-9]{8})\)', line)
    if hook and hook[1] != '00062F18':
        key = hook[1]
        lines.append(f'PPU_FUNC(orig_{key});')
        lines.append(f'PPU_FUNC(sub_{key}) {{ orig_{key}(ctx,base); }}')
        continue
    line = line.replace('std::abort();', '::stop(__func__);')
    if re.match(r'^(?:void|u32) kz_context_(?:saved|switch)\(', line):
        # The disc target links the native Apple Silicon fiber implementation.
        lines.extend(['#ifndef K2X_DISC_ONLY', line, '#endif'])
    else:
        lines.append(line)
Path(sys.argv[2]).write_text('\n'.join(lines) + '\n')

# These slices contain the operating-system-independent kernel object code.
from hashlib import sha256
src = Path(__file__).resolve().parents[2] / 'upstream/runtime/src/imports.cpp'
raw = src.read_bytes()
if sha256(raw).hexdigest() != '3a79d7ee17253155ea3f6a19cf2f53a17515e4c90e3d7e8a242521a6e99fe6f0':
    raise ValueError('Review kernel service ranges for the updated upstream revision')
source = raw.decode().splitlines(keepends=True)
dest = Path(sys.argv[2]).parent
def section(first, last):
    return ''.join(source[first-1:last])
(dest / 'Objects.inc').write_text(section(85,137).replace('static u32 obj_next = 0x8D000100;', ''))
(dest / 'Syscalls.inc').write_text(section(294,321) + section(337,343) + section(358,380))
fs = (src.parent / 'fs.cpp').read_bytes()
if sha256(fs).hexdigest() != 'afbe6d7e8fca9bada07f29d00d0b5e89c2e801212212c7dcea6b823c4dd019a5':
    raise ValueError('Review metadata parser for the updated upstream revision')
(dest / 'Metadata.inc').write_text(''.join(fs.decode().splitlines(keepends=True)[190:201]))
