#!/usr/bin/env python3
"""Download the lab's gallery gists, with every saved revision, as a research dataset.

The gallery index (the Worker in auth/, GET /export) lists the public gists people saved from the
lab. The scripts themselves stay on GitHub; this fetches each gist's revisions and writes:

    <out>/gists.csv              one row per gist
    <out>/revisions.csv          one row per saved revision
    <out>/<gist>/<n>_<date>_<rev>.lvs    the script at each revision, oldest first (n = 001, ...)

Each run syncs: new revisions are downloaded, ones already there are not, and the folder of a gist
that left the index (deleted on GitHub, so withdrawn) is removed.

Pseudonyms: usernames, gist ids and revision ids are replaced by keyed hashes (HMAC-SHA256 with
LVS_PSEUDONYM_KEY), stable across runs, so the dataset can be analysed without who wrote what.
Keep the key apart from the data. --real-names keeps the GitHub names and ids instead.

    python3 tools/collect_gists.py                 # -> ~/levelscript-data/gists
    python3 tools/collect_gists.py --real-names    # -> ~/levelscript-data/gists-real

Keys: each is taken from its environment variable, else from the macOS Keychain (service
"levelscript"), else asked for once and saved in the Keychain, so later runs ask nothing:
    LVS_EXPORT_KEY       the Worker's EXPORT_KEY
    GITHUB_TOKEN         any GitHub token, no scopes needed (5000 requests/hour); also taken from
                         `gh auth token` when the GitHub CLI is signed in
    LVS_PSEUDONYM_KEY    made for you on the first pseudonymised run (back it up: a different key
                         gives different pseudonyms)

Only the standard library.
"""
import argparse
import csv
import hashlib
import hmac
import json
import os
import re
import getpass
import secrets
import shutil
import ssl
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

WORKER = 'https://levelscript-auth.enci-err.workers.dev'
API = 'https://api.github.com'
REPO = Path(__file__).resolve().parent.parent
GIST_DIR = re.compile(r'^[0-9a-f]{12,40}$')   # the folders this script makes (pseudonyms or gist ids)
# python.org's macOS Python has no root certificates until "Install Certificates.command" is run:
# use certifi's when it is there
try:
    import certifi
    TLS = ssl.create_default_context(cafile=certifi.where())
except ImportError:
    TLS = ssl.create_default_context()
MARKER = '.levelscript-gists'   # in a dataset folder: this script may delete withdrawn gists in it
KEYCHAIN = 'levelscript'        # the macOS Keychain service the keys are kept under
DATA = Path('~/levelscript-data').expanduser()


def run(cmd):
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=20)
        return r.stdout.strip() if r.returncode == 0 else None
    except (OSError, subprocess.TimeoutExpired):
        return None


def keychain_get(name):
    return run(['security', 'find-generic-password', '-s', KEYCHAIN, '-a', name, '-w']) if sys.platform == 'darwin' else None


def keychain_put(name, value):
    if sys.platform == 'darwin' and run(['security', 'add-generic-password', '-U', '-s', KEYCHAIN, '-a', name, '-w', value]) is not None:
        print(f'  saved {name} in the Keychain ({KEYCHAIN})', file=sys.stderr)


def key(name, prompt=None, optional=False):
    """A key from the environment, else the Keychain, else asked for (and then kept in the Keychain)."""
    value = os.environ.get(name) or keychain_get(name)
    if value or not prompt:
        return value
    value = getpass.getpass(prompt + (' (Enter to skip): ' if optional else ': ')).strip()
    if value:
        keychain_put(name, value)
    return value or None


class Fetcher:
    def __init__(self, token):
        self.token = token
        self.calls = 0

    def get(self, url, auth=None, raw=False):
        """GET url as JSON (or text with raw). Waits out GitHub's rate limit; None on 404."""
        headers = {'User-Agent': 'levelscript-collect-gists', 'Accept': 'application/vnd.github+json',
                   'X-GitHub-Api-Version': '2022-11-28'}
        if auth:
            headers['Authorization'] = 'Bearer ' + auth
        elif self.token and '/gists/' in url and 'githubusercontent' not in url:
            headers['Authorization'] = 'Bearer ' + self.token
        for attempt in range(5):
            self.calls += 1
            try:
                with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=60, context=TLS) as r:
                    body = r.read().decode('utf-8')
                    return (body if raw else json.loads(body)), r.headers
            except urllib.error.HTTPError as e:
                if e.code == 404:
                    return None, e.headers
                if e.code in (403, 429) and (e.headers.get('x-ratelimit-remaining') == '0' or e.code == 429):
                    reset = int(e.headers.get('x-ratelimit-reset') or 0)
                    wait = max(5, reset - int(time.time()) + 2) if reset else int(e.headers.get('retry-after') or 60)
                    print(f'  GitHub rate limit: waiting {wait} s', file=sys.stderr)
                    time.sleep(wait)
                    continue
                if e.code >= 500:
                    time.sleep(2 ** attempt)
                    continue
                raise SystemExit(f'{url}: HTTP {e.code} {e.read().decode("utf-8", "replace")[:200]}')
            except urllib.error.URLError as e:
                if attempt == 4:
                    raise SystemExit(f'{url}: {e.reason}')
                time.sleep(2 ** attempt)
        raise SystemExit(f'{url}: gave up after retries')

    def pages(self, url):
        """All items of a paginated GitHub list (follows the Link header)."""
        out = []
        while url:
            items, headers = self.get(url)
            if items is None:
                return None
            out.extend(items)
            m = re.search(r'<([^>]+)>;\s*rel="next"', headers.get('Link') or '')
            url = m.group(1) if m else None
        return out


def lvs_file(files):
    return next((f for f in files if f.lower().endswith('.lvs')), None)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--out', type=Path, help='dataset folder, outside the repo (default: ~/levelscript-data/gists, '
                    'or gists-real with --real-names)')
    ap.add_argument('--worker', default=WORKER, help='the gallery Worker (default: %(default)s)')
    ap.add_argument('--real-names', action='store_true', help='keep GitHub usernames and ids (no pseudonyms)')
    ap.add_argument('--api', default=API, help=argparse.SUPPRESS)   # for testing against a stub
    args = ap.parse_args()
    api = args.api.rstrip('/')

    export_key = key('LVS_EXPORT_KEY', 'The Worker\'s EXPORT_KEY')
    if not export_key:
        sys.exit('No export key.')
    token = os.environ.get('GITHUB_TOKEN') or os.environ.get('GH_TOKEN') or run(['gh', 'auth', 'token']) \
        or key('GITHUB_TOKEN', 'A GitHub token (any, no scopes needed)', optional=True)
    if not token:
        print('No GitHub token: GitHub allows 60 requests an hour without one.', file=sys.stderr)
    pkey = None
    if not args.real_names:
        pkey = key('LVS_PSEUDONYM_KEY')
        if not pkey and sys.platform != 'darwin':
            sys.exit('Set LVS_PSEUDONYM_KEY (e.g. openssl rand -hex 32) and keep it, or pass --real-names.')
        if not pkey:
            pkey = secrets.token_hex(32)
            keychain_put('LVS_PSEUDONYM_KEY', pkey)
            print('  made a new pseudonym key. Back it up (Keychain Access: "levelscript", LVS_PSEUDONYM_KEY): '
                  'another key gives other pseudonyms.', file=sys.stderr)

    out = (args.out or DATA / ('gists-real' if args.real_names else 'gists')).expanduser().resolve()
    if out == REPO or REPO in out.parents:
        sys.exit(f'{out} is inside the repository: pick a folder outside it, so the data is never committed.')
    # it deletes withdrawn gists' folders, so only in a folder it made: new, empty, or marked
    if out.exists() and any(out.iterdir()) and not (out / MARKER).exists():
        sys.exit(f'{out} has other files in it: use a new or empty folder for the dataset.')
    out.mkdir(parents=True, exist_ok=True)
    (out / MARKER).write_text('A LevelScript gist dataset (tools/collect_gists.py). It removes withdrawn gists here.\n')

    def pseudo(kind, value, n=16):
        if args.real_names or value is None:
            return value
        return hmac.new(pkey.encode(), f'{kind}:{value}'.encode(), hashlib.sha256).hexdigest()[:n]

    gh = Fetcher(token)
    index, _ = gh.get(args.worker.rstrip('/') + '/export', auth=export_key)
    if index is None:
        sys.exit('The Worker has no /export.')
    gists = index.get('gists', [])
    print(f'{len(gists)} gists in the index')

    gist_rows, rev_rows, kept = [], [], set()
    downloaded = 0
    for n, g in enumerate(sorted(gists, key=lambda g: g.get('indexed') or ''), 1):
        gid = g['id']
        commits = gh.pages(f'{api}/gists/{gid}/commits?per_page=100')
        if commits is None:   # deleted since the last re-check: withdrawn, so not kept
            print(f'  [{n}/{len(gists)}] gone from GitHub, skipped')
            continue
        name = pseudo('gist', gid)
        folder = out / name
        folder.mkdir(exist_ok=True)
        kept.add(name)
        commits.sort(key=lambda c: c['committed_at'])   # GitHub lists newest first
        new_here = 0
        for i, c in enumerate(commits, 1):
            rev = pseudo('rev', c['version'], 12)
            path = folder / f'{i:03d}_{c["committed_at"][:10]}_{rev}.lvs'
            if not path.exists():
                snap, _ = gh.get(f'{api}/gists/{gid}/{c["version"]}')
                f = lvs_file((snap or {}).get('files', {}))
                if not f:
                    continue   # this revision held no .lvs file
                meta = snap['files'][f]
                text = meta.get('content')
                if meta.get('truncated') or text is None:
                    text, _ = gh.get(meta['raw_url'], raw=True)
                path.write_text(text or '', encoding='utf-8')
                new_here += 1
            text = path.read_text(encoding='utf-8')
            st = c.get('change_status') or {}
            rev_rows.append({
                'gist': name, 'revision': i, 'committed_at': c['committed_at'], 'rev': rev, 'file': path.name,
                'lines': text.count('\n') + (1 if text and not text.endswith('\n') else 0), 'bytes': len(text.encode('utf-8')),
                'additions': st.get('additions', ''), 'deletions': st.get('deletions', ''),
            })
        downloaded += new_here
        gist_rows.append({
            'gist': name, 'author': pseudo('user', g.get('owner')), 'file': g.get('file'),
            'description': g.get('description'), 'created': g.get('created'), 'updated': g.get('updated'),
            'indexed': g.get('indexed'), 'revisions': len(commits),
        })
        print(f'  [{n}/{len(gists)}] {name}: {len(commits)} revisions, {new_here} new')

    # withdrawn: a gist folder of ours whose gist is no longer in the index
    removed = 0
    for d in out.iterdir():
        if d.is_dir() and GIST_DIR.match(d.name) and d.name not in kept:
            shutil.rmtree(d)
            removed += 1

    def write_csv(path, rows, fields):
        with open(path, 'w', newline='', encoding='utf-8') as fh:
            w = csv.DictWriter(fh, fieldnames=fields)
            w.writeheader()
            w.writerows(rows)

    write_csv(out / 'gists.csv', gist_rows,
              ['gist', 'author', 'file', 'description', 'created', 'updated', 'indexed', 'revisions'])
    write_csv(out / 'revisions.csv', rev_rows,
              ['gist', 'revision', 'committed_at', 'rev', 'file', 'lines', 'bytes', 'additions', 'deletions'])
    print(f'{len(gist_rows)} gists, {len(rev_rows)} revisions ({downloaded} downloaded now), '
          f'{removed} withdrawn removed, {gh.calls} requests -> {out}')


if __name__ == '__main__':
    main()
