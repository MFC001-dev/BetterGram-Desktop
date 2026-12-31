"""Reproduce the Windows source trees without executing imported client code."""
from __future__ import annotations

import argparse
import gzip
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
PINS = dict(line.split() for line in (ROOT / 'sources.lock').read_text().splitlines())
TELEGRAM = PINS['telegramdesktop/tdesktop']
PORT_BASE = PINS['BetterGram/port-base']
AYU = PINS['AyuGram/AyuGramDesktop']
PORT_TREE = '7eb26b931d9c0998ca5102905d8e7ea969f7cc18'
PATCH_SHA = '44728e3a6ca130a5d54616867a64bf9f4d2ec37076471fba080aeb7d3f126951'
UPDATES = [
    ('desktop.patch.gz', 'a7a915a20325709ef0bd3a0c71eb546af7b4d8d463ab4fbe07c6d66229452f6e',
     'caed4772051cbe9f8cb68ee57e741fb707a3ed4e'),
    ('plugin-timeout.patch.gz', '43734b8f3d4cf0477197e0a587ea73fd0a1c9d3c47641e6055a69c735a3d5134',
     '5fe142c4bd66bc043e8170392807052047b25b62'),
    ('telegram-754-fixes.patch.gz', '15f3f4704ae211e99c59e2e765a98e6924a97adf9fde2d3caff5840380233071',
     '1e08d6068937212e8ee32b4155333a320551de15'),
    ('bettergram.patch.gz', '74071f34e7ac7bcee4dda6e9d1ab4a3d2557baeedba786f96256fdb2f625090d',
     '3869e11fcc1160bc9f5029a05959e25d11226481'),
    ('features.patch.gz', 'e2cccc2e3514d0f54f1a6ed7619f36798d5f0cabf4aad4eca8bbfbc3faa47446',
     '4367129677191d1a741660e0acaa30da44f4e9d5'),
    ('telegram-760-port.patch.gz', '99a69deed0b74796b4e8e930d1ce41d8890af08c36c8b40dd3c5ecd2b1526347',
     'd596d433cab8a2168e06c2060761ce80a04427c3'),
]
BASE_BRANCH = 'telegram-7.6.0'
PORT_BRANCH = 'desktop'
# Final trees already published on PORT_BRANCH by earlier pins of the last
# patch. A verified snapshot may fast-forward from any chain tree or one of
# these retired final trees to the current final tree; anything else is
# rejected as unrelated. Add the previous final tree here whenever the
# last patch pin changes after its tree was published.
RETIRED_FINAL_TREES = ('87e183b3caa1efc065e10a5a32e1cefe3e3da032',
                       '465089f11837bc38f9c876fe42065b8e832a8878',
                       'ec20345dc4c051ea3b0e136cdfcaf78b2c0a3b48',
                       '4602bc29a9659642d06491a68a4d7e1d73558ff6',
                       'c71e879471017969f96426c968ce7e76cfa98012',
                       'db40ec49b5176980454a59bf1cb39456f265a7ee',
                       '94f063e502cf7a3b3d86e1608d7996596956500b',
                       '9699dd9419ca7c8390760c113ac997b7442d2412',
                       'e9efa0a39d6f99a7539888024b8c9c86c2b8f004',
                       '81092473a414f90ec7a1d271c62efdabf11a5f21',
                       'da9752c02df8aaec57610b5d490a992e31a40802',
                       'f889ca5dd217131693a248b5036a6b97981475d2',
                       '17649bdcf0e21e0200c56438419b86b7f94c7ad4',
                       '3c63057954104ac65dda4c2cb7c7a7db12d3d6cd',
                       '28410badd14c1a0fc7370a345628d92380f3737d',
                       '43b3ac0583ba659660994ed0d3ffb65d60d37f52',
                       'bd11d5a5829ad0fe25a6591702475b162efc4bd1',
                       'daaa7eb35025660e38a1aee5301a14d86434cabc',
                       '34921de62edfed88c143890da56d730abba0e763',
                       '942c7080962bc7b365a98be478bdc25ffb86d7d8',
                       '80be44edeac925074086420030213c18a2cc11d7',
                       'f2e68192b9c6ec81a322cf902a7c4a81d90cf249',
                       '0eee3bb0c69ba258f595d9b2ba853228a0a1e0d8',
                       '579bec7c290c9f084c36f344d8a8d076165e179e',
                       'dec918fa5ad4a9b881bfdcdab778192654e0effc',
                       '0d75bd8fcb72541c3526000ae4887f3fd318232a',
                       '183f46851da9be5b346013c5fe4a7968eed978ad',
                       '8bff30a6a70ccb8412bdc0895523880fd6403d6c',
                       '28ae0b6a879abd3e6816f9a9002202db8afef4b4',
                       'e13b3709f8e190b952f078f63f7fb4e0fc456bd9',
                       'b3f62a4d754d8dbb1ed3320ecae440f345c7c172',
                       '5485dd4a5d1dbc36c7d6c4651e5779c82d9d96f3')


def git(*args, data=None, env=None):
    return subprocess.check_output(
        ['git', *args], input=data, env=env, cwd=ROOT,
    ).decode().strip()


def source_trees():
    archive = (ROOT / 'ayugram.patch.gz').read_bytes()
    if hashlib.sha256(archive).hexdigest() != PATCH_SHA:
        raise SystemExit('The compressed patch does not match its SHA-256.')
    if git('rev-parse', TELEGRAM + ':Telegram/lib_ui') != PINS['desktop-app/lib_ui']:
        raise SystemExit('Unexpected upstream UI revision.')
    if git('rev-parse', PORT_BASE + ':Telegram/lib_ui') != PINS['BetterGram/port-base-lib_ui']:
        raise SystemExit('Unexpected historical UI revision.')
    if git('rev-parse', TELEGRAM + ':Telegram/lib_tl') != PINS['desktop-app/lib_tl']:
        raise SystemExit('Unexpected upstream TL revision.')
    workflows = git('rev-parse', 'HEAD:.github/workflows')
    with tempfile.TemporaryDirectory() as tmp:
        index = dict(os.environ, GIT_INDEX_FILE=str(Path(tmp) / 'index'))

        def stage(*args, data=None):
            return git(*args, data=data, env=index)

        def with_local_workflows():
            stage('read-tree', '--prefix=.github/workflows/', workflows)
            return stage('write-tree')

        # Keep this repository's workflows on both branches.
        stage('read-tree', TELEGRAM)
        paths = stage('ls-files', '--', '.github/workflows/').splitlines()
        stage('update-index', '--force-remove', '--', *paths)
        base = with_local_workflows()

        stage('read-tree', PORT_BASE)
        stage('apply', '--cached', '--whitespace=nowarn', '-', data=gzip.decompress(archive))
        actual = stage('write-tree')
        if actual != PORT_TREE:
            raise SystemExit(f'Unexpected integrated tree {actual}')
        for filename, digest, expected in UPDATES:
            patch = (ROOT / filename).read_bytes()
            if hashlib.sha256(patch).hexdigest() != digest:
                raise SystemExit(f'SHA-256 mismatch for {filename}')
            stage('apply', '--cached', '--whitespace=nowarn', '-', data=gzip.decompress(patch))
            actual = stage('write-tree')
            if actual != expected:
                raise SystemExit(f'Unexpected tree after {filename}: {actual}')
        for path in ('Telegram/build/version', 'Telegram/build/qt_version.py',
                     'Telegram/build/prepare', 'cmake'):
            if git('rev-parse', actual + ':' + path) != git('rev-parse', TELEGRAM + ':' + path):
                raise SystemExit(f'Dependency or version drift in {path}')
        return base, with_local_workflows()


def without_workflows(tree):
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, GIT_INDEX_FILE=str(Path(tmp) / 'index'))
        git('read-tree', tree, env=env)
        paths = git('ls-files', '--', '.github/workflows/', env=env).splitlines()
        if paths:
            git('update-index', '--force-remove', '--', *paths, env=env)
        return git('write-tree', env=env)


def publish(base, port):
    def ensure_branch(name, tree, parent, message):
        ref = 'refs/heads/' + name
        if git('ls-remote', '--heads', 'origin', ref):
            git('fetch', '--no-tags', '--depth=1', 'origin', ref)
            existing = git('rev-parse', 'FETCH_HEAD')
            current = git('rev-parse', existing + '^{tree}')
            if not all(c in '0123456789abcdef' for c in tree) or not tree.strip('0') or len(tree) != 40:
                raise SystemExit('Invalid tree. No overwrite.')
            original = without_workflows(current)
            target = without_workflows(tree)
            if original == target:
                return existing
            if (name != PORT_BRANCH or target != UPDATES[-1][2]
                    or original not in [PORT_TREE, *(item[2] for item in UPDATES[:-1]),
                                        *RETIRED_FINAL_TREES]):
                raise SystemExit(f'{name} has unrelated changes. No overwrite.')
            # Only fast-forward a verified snapshot. Keep its own workflows
            # byte-for-byte, even after the workflow on main has changed.
            with tempfile.TemporaryDirectory() as tmp:
                env = dict(os.environ, GIT_INDEX_FILE=str(Path(tmp) / 'index'))
                git('read-tree', target, env=env)
                workflows = git('rev-parse', existing + ':.github/workflows')
                git('read-tree', '--prefix=.github/workflows/', workflows, env=env)
                tree = git('write-tree', env=env)
            parent = existing
            message = f'Update verified BetterGram source snapshot\n\nTelegram Desktop: {TELEGRAM}'
        return git('commit-tree', tree, '-p', parent, '-m', message)

    baseline = ensure_branch(
        BASE_BRANCH, base, 'HEAD', f'Import Telegram Desktop 7.6.0\n\nSource: telegramdesktop/tdesktop@{TELEGRAM}')
    merged = ensure_branch(
        PORT_BRANCH, port, baseline, f'Port AyuGram to Telegram Desktop 7.6.0\n\nSource: AyuGram/AyuGramDesktop@{AYU}\nUI: {PINS["desktop-app/lib_ui"]} + {PINS["AyuGram/lib_ui"]}')
    git('push', '--atomic', 'origin', baseline + ':refs/heads/' + BASE_BRANCH,
        merged + ':refs/heads/' + PORT_BRANCH)
    print(f'{BASE_BRANCH} {baseline}\n{PORT_BRANCH} {merged}')
    if os.environ.get('GITHUB_OUTPUT'):
        with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as out:
            print(f'revision={merged}', file=out)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--publish', action='store_true', help='Create the two branches on origin')
    args = parser.parse_args()
    trees = source_trees()
    print('Verified integrated source tree', UPDATES[-1][2])
    if args.publish:
        publish(*trees)
