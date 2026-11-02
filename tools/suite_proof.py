"""Verify sequential run_suite evidence as a whole, never credit a green shard alone."""
import hashlib
import json
import pathlib
import re
import sys


def source_identity(root):
    """Bind a measurement to current production, unit-test and build source bytes."""
    root = pathlib.Path(root)
    files = [root / 'CMakeLists.txt']
    for directory in ('src', 'tests/unit'):
        files.extend(p for p in (root / directory).rglob('*') if p.suffix in ('.cpp', '.h', '.hpp'))
    sha = hashlib.sha256()
    for path in sorted(files):
        if path.is_file():
            sha.update(path.relative_to(root).as_posix().encode()); sha.update(b'\0'); sha.update(path.read_bytes())
    return sha.hexdigest()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_suite_group(text, root, allow_filtered=False):
    """Return named failures; validate on-disk identity, membership, counts and exits."""
    failures = []
    def refuse(name, detail):
        failures.append((name, detail))
    match = re.search(r'^SUITE MANIFEST: (logs/suite-[\w-]+\.json)$', text, re.M)
    if not match:
        return [('SUITE MANIFEST MISSING', 'Sequential suite requires its actual manifest, not a lone green shard.')]
    path = pathlib.Path(root) / match[1]
    try:
        manifest = json.loads(path.read_text(encoding='utf-8-sig'))
        config = manifest['Config']
        if config not in ('Release', 'Debug'):
            raise ValueError('unsupported configuration')
        identity = re.search(r'^SUITE IDENTITY: (Release|Debug) ([0-9a-f]{64}) ([0-9-]+)$', text, re.M)
        if not identity or identity.groups() != (config, manifest['BinarySha256'].lower(), manifest['Stamp']):
            refuse('SUITE BUILD IDENTITY', 'Wrapper and manifest configuration/build identities disagree.')
        binary = pathlib.Path(root) / manifest['Binary']
        if source_identity(root) != manifest['SourceSha256']:
            refuse('STALE SUITE SOURCE', 'Current source bytes differ from the measured source tree.')
        if manifest['Binary'].replace('\\', '/') != f'build/{config}/unit_tests.exe':
            refuse('SUITE BUILD IDENTITY', 'Binary path and configuration disagree.')
        if not binary.is_file() or digest(binary) != manifest['BinarySha256'].lower():
            refuse('STALE SUITE BINARY', 'Current binary bytes differ from the measured build.')
        if manifest.get('TestSpec', '') and not allow_filtered:
            refuse('FILTERED SUITE', 'A selected test run is not a whole-suite proof.')
        names = manifest['RegisteredNames']
        shards = manifest['Shards']
        if len(names) != len(set(names)) or len(names) != manifest['Registered'] or not names:
            refuse('SUITE REGISTERED COUNT', 'Registered names must be unique and agree with count.')
        indices = [s['Index'] for s in shards]
        if sorted(indices) != list(range(manifest['ShardCount'])):
            refuse('SUITE SHARD MEMBERSHIP', 'Missing or duplicated shard index.')
        registered, executed = [], []
        for shard in shards:
            registered.extend(shard['RegisteredNames'])
            if shard['Registered'] != len(shard['RegisteredNames']):
                refuse('SUITE SHARD COUNT', 'Registered shard count differs from its case names.')
            if shard['Outcome'] == 'empty' and shard['Registered'] == 0:
                continue
            rel = shard['Log'].replace('\\', '/')
            expected = f"logs/suite-{manifest['Stamp']}-{config}-shard{shard['Index']:02d}.log"
            if rel != expected:
                refuse('SUITE SHARD IDENTITY', 'Shard log belongs to another run/configuration.')
                continue
            log = pathlib.Path(root) / rel
            if not log.is_file():
                refuse('SUITE SHARD MISSING', rel); continue
            if digest(log) != shard['LogSha256'].lower():
                refuse('SUITE SHARD HASH', rel); continue
            raw = log.read_text(encoding='utf-8-sig', errors='replace')
            if 'Filters:' in raw and not allow_filtered:
                refuse('FILTERED SHARD', rel)
            finished = re.findall(r'^\d+\.\d+ s: (.*)$', raw, re.M)
            # Catch2 prints the enclosing case duration once per SECTION. The
            # runner measures distinct registered names, then cross-checks the
            # case summary; repeated section visits are not additional cases.
            finished = list(dict.fromkeys(n.rstrip() for n in finished
                                         if n.rstrip() in shard['RegisteredNames']))
            executed.extend(finished)
            summary = re.search(r'All tests passed \(.*?in (\d+) test case|^test cases:\s*(\d+)', raw, re.M)
            if not summary or int(next(x for x in summary.groups() if x)) != len(finished):
                refuse('SUITE SHARD SUMMARY', rel)
            if shard['ExitCode'] != 0 or shard['Outcome'] != 'ran' or re.search(r'^test cases:.*\b[1-9]\d* failed', raw, re.M):
                refuse('FAILED SUITE SHARD', rel)
            if shard['Executed'] != len(finished) or sorted(finished) != sorted(shard['RegisteredNames']):
                refuse('SUITE SHARD EXECUTION', rel)
        if sorted(registered) != sorted(names) or len(registered) != len(set(registered)):
            refuse('SUITE CASE MEMBERSHIP', 'Shards must partition every registered case exactly once.')
        if sorted(executed) != sorted(names) or len(executed) != len(set(executed)):
            refuse('SUITE INCOMPLETE', f'{len(executed)} executed / {len(names)} registered.')
        count = re.search(r'^SUITE: executed (\d+) of (\d+) registered; (\d+) did not run', text, re.M)
        if not count or tuple(map(int, count.groups())) != (len(executed), len(names), 0):
            refuse('SUITE COUNT LINE', 'Wrapper count must match actual shard membership and execution.')
        if manifest['Executed'] != len(executed) or manifest['DidNotRun'] != 0:
            refuse('SUITE MANIFEST COUNT', 'Manifest counts disagree with actual logs.')
    except (OSError, ValueError, KeyError, TypeError) as exc:
        refuse('SUITE MANIFEST INVALID', str(exc))
    return failures


def validate_suite(text, root, allow_filtered=False):
    """Check every suite in a multi-configuration wrapper, including failed groups."""
    starts = [match.start() for match in re.finditer(r'^SUITE IDENTITY:', text, re.M)]
    if not starts:
        return validate_suite_group(text, root, allow_filtered)
    starts.append(len(text))
    failures = []
    for start, end in zip(starts, starts[1:]):
        failures.extend(validate_suite_group(text[start:end], root, allow_filtered))
    return failures


if __name__ == '__main__' and sys.argv[1:] == ['--source-identity']:
    print(source_identity(pathlib.Path(__file__).resolve().parents[1]))
