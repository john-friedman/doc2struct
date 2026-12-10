"""Build, install, verify, and archive the C SDK and standalone CLI.

Run from any directory with a C toolchain and CMake on PATH.
Linux releases run this in manylinux_2_34 on the target architecture.
"""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from smoke_release import native_smoke

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--platform', required=True, help='Archive platform label, e.g. linux_aarch64')
    parser.add_argument('--output', type=Path, default=ROOT / 'dist')
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build/native-release')
    parser.add_argument('--cmake-arg', action='append', default=[])
    args = parser.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9_-]+', args.platform):
        parser.error('Invalid platform label')
    output, build = args.output.resolve(), args.build_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    configure = ['cmake', '-S', str(ROOT), '-B', str(build), '-DCMAKE_BUILD_TYPE=Release',
                 '-DDOC2STRUCT_BUILD_PYTHON=OFF', '-DDOC2STRUCT_BUILD_CLI=ON',
                 *args.cmake_arg, '-DDOC2STRUCT_PORTABLE_CPU=ON']
    subprocess.run(configure, check=True)
    subprocess.run(['cmake', '--build', str(build), '--config', 'Release', '--parallel', '2'], check=True)
    header = (ROOT / 'c/include/doc2struct/doc2struct.h').read_text()
    version = re.search(r'#define DOC2STRUCT_VERSION "([^"]+)"', header).group(1)
    for kind in ('sdk', 'cli'):
        name = f'doc2struct-{version}-{args.platform}-{kind}'
        with tempfile.TemporaryDirectory(prefix='doc2struct-package-') as temp:
            stage = Path(temp) / name
            for component in (('sdk', 'cli') if kind == 'sdk' else ('cli',)):
                subprocess.run(['cmake', '--install', str(build), '--config', 'Release', '--component', component, '--prefix', str(stage)], check=True)
            archive_format = 'zip' if args.platform.startswith('win') else 'gztar'
            archive = Path(shutil.make_archive(str(output / name), archive_format, root_dir=temp, base_dir=name))
            # Relocate the archive before checking it; original build/stage paths
            # must not supply libraries or headers by accident.
            unpacked = Path(temp) / 'unpacked'
            shutil.unpack_archive(archive, unpacked)
            native_smoke(unpacked / name, sdk=kind == 'sdk')
            checksum = hashlib.sha256(archive.read_bytes()).hexdigest()
            archive.with_name(archive.name + '.sha256').write_text(checksum + '  ' + archive.name + '\n', encoding='ascii')
            print('Verified ' + str(archive), flush=True)


if __name__ == '__main__':
    main()
