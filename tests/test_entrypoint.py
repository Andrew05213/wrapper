"""Exercise the container entrypoint with a local, non-networked launcher."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ContainerLogin(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.work = Path(directory.name)
        script = (ROOT / 'entrypoint.sh').read_text().replace('/app/rootfs', './rootfs')
        (self.work / 'entrypoint.sh').write_text(script)
        # Skip container ownership changes when running as a non-root developer.
        (self.work / 'chown').write_text('#!/bin/sh\nexit 0\n')
        (self.work / 'chown').chmod(0o755)
        launcher = self.work / 'wrapper-lite-rootless'
        launcher.write_text(r'''#!/usr/bin/env python3
import json, os, sys
args = sys.argv[1:]
assert 'USERNAME' not in os.environ and 'PASSWORD' not in os.environ
assert not any('SENTINEL' in arg for arg in args)
assert args[args.index('--base-dir')+1] == '/data'
assert '--debug' in args
if '--login-stdin' in args:
    assert '--code-from-file' in args and '--login' not in args
    assert json.load(sys.stdin) == {'appleEmail': 'SENTINEL@example.invalid',
                                    'applePassword': ' SENTINEL:"\\$\n字 '}
    print('fixture_login')
    sys.exit(int(os.environ.get('LOGIN_RESULT', '0')))
print('fixture_service')
''')
        launcher.chmod(0o755)

    def start(self, expected, **env):
        p = subprocess.run(['sh', 'entrypoint.sh', '--debug'], cwd=self.work,
                           env={'PATH': str(self.work) + ':' + os.environ['PATH'], **env},
                           capture_output=True, timeout=10)
        self.assertNotIn(b'SENTINEL', p.stdout + p.stderr)
        self.assertEqual(p.returncode, expected, p.stderr)
        return p.stdout

    def test_existing_database(self):
        folder = self.work / 'rootfs/data/mpl_db'
        folder.mkdir(parents=True)
        (folder / 'kvs.sqlitedb').touch()
        self.assertEqual(self.start(0), b'fixture_service\n')

    def test_credentials_and_failure(self):
        self.assertNotIn(b'fixture_service', self.start(1))
        credentials = dict(USERNAME='SENTINEL@example.invalid', PASSWORD=' SENTINEL:"\\$\n字 ')
        failure = self.start(7, LOGIN_RESULT='7', **credentials)
        self.assertTrue(failure.endswith(b'fixture_login\n'))
        success = self.start(0, **credentials)
        self.assertTrue(success.endswith(b'fixture_login\nfixture_service\n'))
