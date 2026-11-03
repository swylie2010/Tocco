"""Prepare the optional Python guest beside a test binary on a clean machine.

The launch guard accepts a local .venv, not an arbitrary interpreter on PATH.
This prepares test outputs only; it does not change the shipped application.
"""
import argparse
from pathlib import Path
import shutil
import venv

parser = argparse.ArgumentParser()
parser.add_argument('binary_directory', type=Path)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
destination = args.binary_directory.resolve()
if not destination.is_relative_to(root) or not (destination / 'unit_tests.exe').is_file():
    parser.error('Expected a built unit_tests.exe inside this checkout')
venv.EnvBuilder(system_site_packages=True, with_pip=False).create(destination / '.venv')
shutil.copytree(root / 'guest', destination / 'guest', dirs_exist_ok=True,
                ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
print(f'Test guest ready: {destination}')
