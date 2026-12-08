"""Repair the extension's platform dependencies for redistribution."""
import argparse
from pathlib import Path
import platform
import subprocess
import sys


def repair(wheel, destination):
    destination.mkdir(parents=True, exist_ok=True)
    if sys.platform == 'win32':
        command = ['delvewheel', 'repair', '--include', 'vcruntime140.dll',
                   '--ignore-existing', '--analyze-existing', '--no-mangle-all']
    elif sys.platform == 'darwin':
        command = ['delocate-wheel', '--require-archs', platform.machine()]
    else:
        command = ['auditwheel', 'repair', '--plat', 'manylinux_2_34_' + platform.machine()]
    subprocess.run(command + ['-w', str(destination), str(wheel)], check=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('wheel', type=Path)
    parser.add_argument('destination', type=Path)
    args = parser.parse_args()
    repair(args.wheel, args.destination)
