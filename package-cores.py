"""Package core updates only. Run after build-cores.sh."""
import hashlib
from pathlib import Path
import re
import tarfile
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

root = Path(__file__).resolve().parent
out = root / 'out'
dest = root / 'downloads'
dest.mkdir(exist_ok=True)
packages = {
    'OpenATM-NES': ('fceumm-musl.so', 'openatm/emulators/cores/fceumm_libretro.so', 'fceumm'),
    'RetroArch-ARMv7-glibc-NES': ('fceumm-gnu.so', 'fceumm_libretro.so', 'fceumm'),
    'OpenATM-N64': ('native.so', 'ports/openatm-n64-rc1/native.so', 'nead'),
    'OpenATM-PSX': ('atm-psx.so', 'ports/openatm-psx-rc1/atm-psx.so', 'libchdr'),
}
checks = []
for title, (name, target, dep) in packages.items():
    data = (out / name).read_bytes()
    if (data[:6] != b'\x7fELF\x01\x01' or data[18:20] != b'\x28\x00' or
            not data[37] & 4 or b'retro_run\0' not in data or
            re.search(rb'(?i)private key|/mnt/[a-z]/|/grav/|/home/|[a-z]:\\users\\|ghp_|github_pat_', data)):
        raise ValueError(name)
    if (b'libc.so.6\0' in data) != ('glibc' in title):
        raise ValueError('ABI mismatch')
    entries = {target: data}
    doc = 'OpenATM-Guides/' + title + '/'
    for file in ('INSTALL.md', 'INSTALL.ru.md', 'build-cores.sh', 'Makefile', 'BUILD.md'):
        entries[doc + file] = (root / file).read_bytes()
        if file.startswith('INSTALL'):
            entries[doc + file] = entries[doc + file].replace(b'](downloads/', b'](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/downloads/')
    # Include the exact library sources, including upstream notices and local edits.
    entries[doc + dep + '.tar.gz'] = (root / 'sources' / (dep + '.tar.gz')).read_bytes()
    with tarfile.open(root / 'sources' / (dep + '.tar.gz')) as src:
        for path in {'nead':['LICENSES'], 'fceumm':['Copying','src/ntsc/license.txt'],
                     'libchdr':['LICENSE.txt','deps/lzma-26.02/LICENSE']}[dep]:
            entries[doc + path] = src.extractfile(path).read()
    if dep == 'nead':
        for file in sorted((root / 'n64-native').glob('*')):
            if file.suffix in ('.h', '.c', '.py'):
                entries[doc + 'n64-native/' + file.name] = file.read_bytes()
        entries[doc + 'frontend/libretro.h'] = (root / 'frontend/libretro.h').read_bytes()
    if dep == 'libchdr':
        for file in sorted((root / 'sources/notices').glob('*.txt')):
            entries[doc + file.name] = file.read_bytes()
    path = dest / (title + '.zip')
    with ZipFile(path, 'w') as archive:
        for member, content in sorted(entries.items()):
            info = ZipInfo(member)
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, content, compress_type=ZIP_DEFLATED)
    with ZipFile(path) as archive:
        if archive.testzip() or archive.read(target) != data:
            raise ValueError(path)
    checks.append(hashlib.sha256(path.read_bytes()).hexdigest() + '  ' + path.name)
(dest / 'SHA256SUMS').write_bytes(('\n'.join(checks) + '\n').encode())
print(*checks, sep='\n')
