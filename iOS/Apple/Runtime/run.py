from pathlib import Path
import subprocess
import sys
import tempfile
import os

from prepare_disc import validate_disc, fingerprint

work = Path(sys.argv[1]).resolve()
elf = work / 'EBOOT.elf'
args = sys.argv[2:]
if args not in ([], ['--self-test'], ['--window']):
    sys.exit('Usage: run-runtime.sh --disc-only [--self-test | --window]')

disc = Path(os.environ.get(
    'K2X_DISC', Path.home() / 'Documents/Killzone/BCES00081 Disc',
)).resolve()
disc_elf = validate_disc(disc)
if not elf.is_file() or fingerprint(elf) != fingerprint(disc_elf):
    sys.exit('Prepared executable does not match the EU 01.01 disc')
out = work

trace = out / {'--self-test': 'checks.log', '--window': 'startup-window.log'}.get(
    next(iter(args), ''), 'startup.log')
env = os.environ.copy()
programs = work / 'gamedata/shaders/programs.bin'
if programs.is_file():
    env.setdefault('KZ_PROGRAMS', str(programs))
print(f'Log: {trace}', flush=True)
with tempfile.TemporaryDirectory(dir=out, prefix='profile-') as profile, trace.open('wb') as log:
    try:
        result = subprocess.run([work/'mac/startup/startup', elf, disc, "", *args], cwd=profile, timeout=30, env=env,
                                stdout=log, stderr=subprocess.STDOUT)
    except subprocess.TimeoutExpired:
        sys.exit('Startup timed out after 30 seconds')
with trace.open('rb') as log:
    log.seek(max(0, trace.stat().st_size - 1500))
    print(''.join(c if c.isprintable() or c=='\n' else '?' for c in log.read().decode(errors='replace')))
if result.returncode < 0:
    print(f'Startup terminated by signal {-result.returncode}', file=sys.stderr)
sys.exit(result.returncode if result.returncode >= 0 else 128-result.returncode)
