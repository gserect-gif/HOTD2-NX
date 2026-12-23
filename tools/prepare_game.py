"""Generate private translation from locally extracted Dreamcast USA v1.001 binaries."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--translator', required=True, type=Path)
p.add_argument('--data', required=True, type=Path, help='Directory containing extracted game binaries')
p.add_argument('--output', required=True, type=Path, help='New private output directory outside repository')
a = p.parse_args()
data, out, translator = a.data.resolve(), a.output.resolve(), a.translator.resolve()
if out.exists(): p.error('Output directory must not exist')
if out.is_relative_to(root): p.error('Keep generated game code outside the repository')
if not translator.is_file(): p.error('Translator executable not found')
names = ['1ST_READ.BIN'] + [f'boss-{i}.bin' for i in range(6)] + [f'prg-{i}.bin' for i in range(2)]
for name in names:
    if not (data / name).is_file(): p.error(f'Missing {name}')
if hashlib.sha1((data / names[0]).read_bytes()).hexdigest() != 'f7854d6dfda2cea74de90bee49dbf2dde7b89a37':
    p.error('Unsupported boot binary; expected Dreamcast USA v1.001')
out.mkdir(parents=True)
inputs = out / 'inputs'; inputs.mkdir()
for name in names: shutil.copy2(data / name, inputs / name)
raw = out / 'generated-new'; raw.mkdir()
for cfg in sorted((root / 'configs').glob('hotd2*.toml')):
    target = inputs / cfg.name; shutil.copy2(cfg, target)
    flags = [] if cfg.name == 'hotd2.toml' else ['--no-fold', '--overlay']
    subprocess.run([str(translator), 'game', '--config', str(target), '--out-dir', str(raw), *flags], cwd=inputs, check=True)
split = out / 'generated-split-v2'
subprocess.run([sys.executable, str(root / 'tools/split_translation.py'), str(raw), str(split), '--limit', '3000000'], check=True)
subprocess.run([sys.executable, str(root / 'hotd2-fresh/prepare_native.py'), str(split), str(out / 'generated-fast-v3')], check=True)
print('Private translation prepared:', out / 'generated-fast-v3')
