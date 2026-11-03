"""Validate the exact front-folder ZIP a person downloads, including installer bytes."""
import hashlib
import json
from pathlib import Path
import sys
import zipfile

archive = Path(sys.argv[1])
with zipfile.ZipFile(archive) as bundle:
    names = {name.replace('\\', '/'): name for name in bundle.namelist()}
    for required in ('Tocco/START HERE.txt', 'Tocco/INSTALL/START HERE.cmd',
                     'Tocco/INSTALL/Setup.ps1', 'Tocco/INSTALL/README.txt',
                     'Tocco/INSTALL/release.json'):
        assert required in names, f'Missing front-door file: {required}'
    release = json.loads(bundle.read(names['Tocco/INSTALL/release.json']).decode('utf-8-sig'))
    installer = 'Tocco/INSTALL/' + release['filename']
    assert installer in names, 'Installer missing from the download'
    with bundle.open(names[installer]) as stream:
        digest = hashlib.file_digest(stream, 'sha256').hexdigest()
    assert digest == release['sha256'], 'Installer differs from the file the setup window will accept'
    assert bundle.getinfo(names[installer]).file_size > 100_000_000, 'Unexpectedly small installer'
print(f'PASS: downloadable front folder, startup files and exact installer bytes: {archive}')
