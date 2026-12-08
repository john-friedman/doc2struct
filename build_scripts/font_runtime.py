"""Build/cache the pinned font backend for a source installation."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

from build_pdfium_font_copy import PDFIUM_REVISION, BRIDGE_ABI, inputs_sha256

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--platform', required=True)
    ap.add_argument('--output', type=Path, required=True)
    ap.add_argument('--source', type=Path)
    ap.add_argument('--check-only', action='store_true', help='Verify a prebuilt runtime without fetching or building')
    args = ap.parse_args()
    metadata = args.output / 'version.json'
    if metadata.exists():
        record = json.loads(metadata.read_text(encoding='utf8'))
        name = 'doc2struct_fonts.dll' if args.platform.startswith('win_') else (
            'libdoc2struct_fonts.dylib' if args.platform.startswith('macos_') else 'libdoc2struct_fonts.so')
        binary = args.output / name
        if (record.get('revision') == PDFIUM_REVISION and record.get('bridge_abi') == BRIDGE_ABI
                and record.get('platform') == args.platform
                and record.get('inputs_sha256') == inputs_sha256() and binary.is_file()
                and record.get('sha256') == hashlib.sha256(binary.read_bytes()).hexdigest()):
            return
    if args.check_only:
        ap.error('Prebuilt font runtime does not match the pinned inputs, platform, ABI and checksum')
    if args.source is None:
        ap.error('--source is required when building a font runtime')
    command = [sys.executable, str(ROOT / 'build_scripts/build_pdfium_font_copy.py'),
               '--fetch', '--source', str(args.source.resolve()), '--output-dir', str(args.output.resolve())]
    if args.platform == 'linux_arm64': command += ['--target-cpu', 'arm64']
    subprocess.run(command, check=True)


if __name__ == '__main__': main()
