"""Generate fail-fast host boundaries for the table probe only."""
from pathlib import Path
import re
import sys

upstream = Path(__file__).resolve().parents[2] / 'upstream'
with Path(sys.argv[1]).open('w') as out:
    print('#include <kz/ppu_context.h>\n#include <kz/spu_context.h>\n#include <cstdlib>', file=out)
    for cpu in ['ppu', 'spu']:
        if cpu == 'spu':
            print('namespace kz {', file=out)
        header = (upstream / f'runtime/include/kz/{cpu}_context.h').read_text()
        for signature in re.findall(r'^.*?KZ_RT ([^;\n]+);', header, re.MULTILINE):
            if signature.split('(')[0].split()[-1] in {'kz_import', 'kz_guest_us', 'kz_timebase', 'kz_clock_stop'}:
                continue
            if '--no-hooks' in sys.argv[2:] and any(
                name in signature for name in ('kz_jump_slot(', 'kz_long_jump(')
            ):
                continue
            print(signature, '{ std::abort(); }', file=out)
        if cpu == 'spu':
            print('}', file=out)
    if '--no-hooks' not in sys.argv[2:]:
        for line in (upstream / 'tools/ppurecomp/hooks.txt').read_text().splitlines():
            if line.strip() and not line.startswith('#'):
                address = int(line.split()[0], 16)
                print(f'PPU_FUNC(sub_{address:08X}) {{ std::abort(); }}', file=out)
