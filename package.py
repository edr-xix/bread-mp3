"""Build the bread-mp3 Entware package (.ipk) for armv7-3.2."""
import argparse
import gzip
import io
import os
from pathlib import Path, PurePosixPath
import re
import struct
import tarfile
import tempfile

BASE = Path(__file__).resolve().parent
PACKAGE = 'bread-mp3'
VERSION = '0.0.2-1'
ARCHITECTURE = 'armv7-3.2'
DEPENDS = 'bread-app-runtime (>= 0.4-2), bread-menuext (>= 0.3-2)'
MAINTAINER = 'edr-xix <support@fstab.uk>'


def archive(files):
    """Deterministic GNU tar + gzip matching bread-sdk packaging."""
    names = [PurePosixPath(name) for name in files]
    if any(name.is_absolute() or '..' in name.parts or str(name) == '.' for name in names):
        raise ValueError('Archive members must have relative payload paths')
    directories = {parent for name in names for parent in name.parents if str(parent) != '.'}
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode='w', format=tarfile.GNU_FORMAT) as tar:
        for directory in sorted(directories):
            info = tarfile.TarInfo('./' + str(directory) + '/')
            info.type, info.mode = tarfile.DIRTYPE, 0o755
            info.mtime = info.uid = info.gid = 0
            info.uname = info.gname = ''
            tar.addfile(info)
        for name, (data, mode) in sorted(files.items()):
            info = tarfile.TarInfo('./' + str(PurePosixPath(name)))
            info.size, info.mode = len(data), mode
            info.mtime = info.uid = info.gid = 0
            info.uname = info.gname = ''
            tar.addfile(info, io.BytesIO(data))
    compressed = io.BytesIO()
    with gzip.GzipFile(fileobj=compressed, filename='', mode='wb', mtime=0,
                       compresslevel=9) as stream:
        stream.write(raw.getvalue())
    return compressed.getvalue()


def read_service(registry_text):
    for line in registry_text.splitlines():
        if line.startswith('service='):
            service = line.split('=', 1)[1].strip()
            if not re.fullmatch(r'[a-z][a-z0-9_]{0,47}', service):
                raise ValueError(f'Invalid service name in registry: {service!r}')
            return service
    raise ValueError('Registry file is missing service=')


def build_ipk(binary_path, registry_path, output_path):
    binary_path = Path(binary_path)
    registry_path = Path(registry_path)
    output_path = Path(output_path)

    binary = binary_path.read_bytes()
    if len(binary) < 52 or binary[:7] != b'\x7fELF\x01\x01\x01':
        raise ValueError('bread-mp3 must be an ELF32 little-endian binary')
    e_type, e_machine = struct.unpack_from('<HH', binary, 16)
    e_flags = struct.unpack_from('<I', binary, 36)[0]
    if e_type not in (2, 3) or e_machine != 40 or not (e_flags & 0x400):
        raise ValueError('bread-mp3 must be an ARM hard-float executable')

    reg_bytes = registry_path.read_bytes().replace(b'\r\n', b'\n')
    if len(reg_bytes) > 4096:
        raise ValueError('Registry file exceeds 4 KB limit')
    service = read_service(reg_bytes.decode('utf-8'))

    data_files = {
        'opt/lib/bread-mp3/bread-mp3': (binary, 0o755),
        'opt/etc/bread-menu/apps.d/bread-mp3.conf': (reg_bytes, 0o644),
    }

    installed_size = sum(len(data) for data, _ in data_files.values())
    control = f'''Package: {PACKAGE}
Version: {VERSION}
Architecture: {ARCHITECTURE}
Section: sound
Priority: optional
Reboot-Required: yes
Depends: {DEPENDS}
Maintainer: {MAINTAINER}
License: CC0-1.0
URL: https://github.com/edr-xix/bread-mp3
Description: Local MP3 player for Bread OS (0.x pre-release, AI-generated with Gemini Helium High, not independently audited). Internal/SD/USB browsing, time/progress views, repeat, shuffle, resume state.
Installed-Size: {installed_size}
'''.encode('utf-8')

    postinst = f'''#!/bin/sh
[ -n "${{IPKG_INSTROOT:-}}${{OPKG_INSTROOT:-}}" ] && exit 0
/bin/sh /opt/lib/bread-menuext/bread-menu sync --require {service}
rc=$?
case "$rc" in
    0|3) exit 0 ;;
    *) exit "$rc" ;;
esac
'''.encode('utf-8')

    prerm = f'''#!/bin/sh
[ -n "${{IPKG_INSTROOT:-}}${{OPKG_INSTROOT:-}}" ] && exit 0
[ "${{1:-}}" = "upgrade" ] && exit 0
killall bread-mp3 2>/dev/null || true
sleep 1
killall -9 bread-mp3 2>/dev/null || true
REG=/opt/etc/bread-menu/apps.d/bread-mp3.conf
if [ ! -e "$REG" ]; then
    exit 0
fi
mv "$REG" "$REG.removing" || exit 1
/bin/sh /opt/lib/bread-menuext/bread-menu sync --require {service}
rc=$?
case "$rc" in
    0|3) rm -f "$REG.removing"; exit 0 ;;
    *) mv "$REG.removing" "$REG"; exit 1 ;;
esac
'''.encode('utf-8')

    package = archive({
        'debian-binary': (b'2.0\n', 0o644),
        'control.tar.gz': (archive({
            'control': (control, 0o644),
            'postinst': (postinst, 0o755),
            'prerm': (prerm, 0o755),
        }), 0o644),
        'data.tar.gz': (archive(data_files), 0o644),
    })

    output_path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(prefix='.' + output_path.name + '.',
                                         dir=output_path.parent, delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(package)
            stream.flush()
            os.fsync(stream.fileno())
        os.chmod(temporary, 0o644)
        os.chmod(temporary, 0o644)
        temporary.replace(output_path)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()
    return output_path


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, default=BASE / 'bread-mp3')
    parser.add_argument('--registry', type=Path, default=BASE / 'bread-mp3.registry')
    parser.add_argument('--output', type=Path,
                        default=BASE / f'dist/{PACKAGE}_{VERSION}_{ARCHITECTURE}.ipk')
    args = parser.parse_args()
    built = build_ipk(args.binary, args.registry, args.output)
    print(f'Built {built} ({built.stat().st_size} bytes)')
