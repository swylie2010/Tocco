"""F74 installed help parity and state isolation, using the production MCP route.
Cost: one isolated headless process, no recording, provider or developer profile.
Run via run.ps1 with --installed pointing outside the repository.
"""
import argparse
import json
import tempfile
from pathlib import Path
from test_f52_installed import Session, sha, verify_install


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--installed', type=Path, required=True)
    args = parser.parse_args()
    installed = args.installed.resolve()
    assert not installed.is_relative_to(Path(__file__).resolve().parents[2])
    inventory = verify_install(installed)
    root = Path(tempfile.mkdtemp(prefix='Tocco-F74-help-'))
    report = {'installed': str(installed), 'binary_sha256': sha(installed/'Tocco.exe'),
              'status': 'running', 'native_accessibility': 'not measured by this test'}
    print('ARTIFACTS:', root, flush=True)
    with (root/'commands.jsonl').open('w', encoding='utf-8') as log:
        session = Session(installed, root, log)
        try:
            before = session.state()
            undo_before = session.tool('get_undo_history')
            for query, expected in [('save writable', 'keep the song open'),
                                    ('audio device', 'Audio Settings'),
                                    ('available loops', 'Finding available loops'),
                                    ('section edges', 'Split at section edges'),
                                    ('section edges', 'Keep each with its start'),
                                    ('finish song', 'it does not offer AAC'),
                                    ('nonesuchxyz', 'No matching help')]:
                answer = session.command('search_help', query=query)
                assert expected in json.dumps(answer), (query, answer)
            assert session.state()['tracks'] == before['tracks']
            undo_after = session.tool('get_undo_history')
            for key in ('undo_history_size', 'redo_history_size', 'can_undo', 'can_redo'):
                assert undo_after[key] == undo_before[key], (key, undo_before, undo_after)
            manual = (installed/'MANUAL.md').read_text(encoding='utf-8')
            assert 'Finish Song offers WAV, MP3 and AIFF.' in manual
            assert 'Finish Song does not offer AAC' in manual
            assert 'Finish Song offers MP3 and AAC/M4A' not in manual
            assert (installed/'GUIDE.md').is_file()
            assert (installed/'assets/help/first-hour.md').is_file()
            assert verify_install(installed) == inventory
            report['status'] = 'passed'
        except Exception as error:
            report['status'] = 'failed'
            report['error'] = repr(error)
            raise
        finally:
            session.close()
            (root/'report.json').write_text(json.dumps(report, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
