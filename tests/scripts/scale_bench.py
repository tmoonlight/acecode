#!/usr/bin/env python3
"""Time the daemon endpoints the sidebar hits, with many tasks and many skills.

Builds an isolated profile (fake home) holding N no-workspace sessions (one
working directory and one project directory each, the way the daemon stores
them) and M skills with supporting files, starts the given daemon against it and
times the requests the Web sidebar and the slash menu make. Nothing outside the
fixture directory is read or written.

    python -I tests/scripts/scale_bench.py --binary <acecode> [--sessions 3000] [--skills 400]

Use --root to keep the fixture between runs (the second run then measures a
restart that finds the saved metadata index). --grouped N makes the newest N
tasks runs of one scheduled task, which the sidebar shows as a single group at
the top of the list. Numbers
to expect on a fast disk are in docs/sidebar-cold-start.md.
"""
import argparse
import datetime as dt
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import urllib.error
import urllib.request


def fnv1a_64(data: bytes) -> int:
    value = 14695981039346656037
    for byte in data:
        value ^= byte
        value = (value * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return value


def cwd_hash(path: Path) -> str:
    # Same normalisation as src/base/utils/cwd_hash.cpp: resolved path, forward
    # slashes, ASCII lowercase, no trailing slash, FNV-1a 64.
    text = os.path.realpath(str(path))
    if text.startswith('\\\\?\\'):
        text = text[4:]
    text = text.replace('\\', '/')
    text = ''.join(chr(ord(c) + 32) if 'A' <= c <= 'Z' else c for c in text)
    while len(text) > 1 and text.endswith('/'):
        text = text[:-1]
    return format(fnv1a_64(text.encode('utf-8')), '016x')


def stamp(moment: dt.datetime) -> str:
    return moment.strftime('%Y-%m-%dT%H:%M:%SZ')


def write_session(project_dir: Path, session_id: str, cwd: Path, moment: dt.datetime,
                  title: str, no_workspace: bool, loop_id: str = ''):
    project_dir.mkdir(parents=True, exist_ok=True)
    meta = {
        'id': session_id, 'cwd': str(cwd), 'created_at': stamp(moment),
        'updated_at': stamp(moment + dt.timedelta(minutes=3)), 'message_count': 4,
        'summary': title, 'provider': 'openai', 'model': 'main-model', 'model_preset': 'main',
        'title': title, 'title_source': 'generated', 'permission_mode': 'default',
        'turn_count': 2, 'last_user_message_at': stamp(moment), 'last_turn_outcome': 'completed',
    }
    if no_workspace:
        meta['no_workspace'] = True
    if loop_id:
        meta['loop_execution'] = {'loop_id': loop_id, 'run_id': f'run-{session_id}'}
    (project_dir / f'{session_id}.meta.json').write_text(json.dumps(meta, ensure_ascii=False),
                                                         encoding='utf-8')
    lines = []
    for turn in range(2):
        lines.append(json.dumps({'role': 'user', 'content': f'{title} question {turn}',
                                 'uuid': f'{session_id}-u{turn}', 'timestamp': stamp(moment)}))
        lines.append(json.dumps({'role': 'assistant', 'content': f'Answer {turn}.',
                                 'uuid': f'{session_id}-a{turn}', 'timestamp': stamp(moment)}))
    (project_dir / f'{session_id}.jsonl').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def build_fixture(root: Path, sessions: int, skills: int, grouped: int = 0) -> dict:
    profile = root / 'profile'
    data = profile / '.acecode'
    (profile / 'AppData').mkdir(parents=True, exist_ok=True)
    data.mkdir(parents=True, exist_ok=True)
    (data / 'config.json').write_text(json.dumps({
        'saved_models': [{'name': 'main', 'provider': 'openai', 'base_url': 'http://127.0.0.1:9/v1',
                          'api_key': 'fixture', 'model': 'main-model'}],
        'default_model_name': 'main', 'sandbox': {'enabled': False},
        'migrations': {'disable_sandbox_once': True}, 'network': {'proxy_mode': 'off'},
        'web_ui': {'home_intent_prompts': False, 'follow_up_prompts': False},
    }, indent=2), encoding='utf-8')

    # Skills: <category>/<name>/SKILL.md plus the supporting files a real skill carries.
    # The cost of a scan follows the number of directories, not the number of skills.
    body = '\n'.join(f'Step {line}: do the thing.' for line in range(60))
    for index in range(skills):
        skill = data / 'skills' / f'cat{index % 20:02d}' / f'skill-{index:04d}'
        for sub in ('references', 'scripts', 'assets/templates'):
            (skill / sub).mkdir(parents=True, exist_ok=True)
        (skill / 'SKILL.md').write_text(
            f'---\nname: skill-{index:04d}\ndescription: Use when the task is about topic {index}.\n'
            f'---\n\n# skill-{index:04d}\n\n{body}\n', encoding='utf-8')
        for ref in range(4):
            (skill / 'references' / f'ref{ref}.md').write_text(body, encoding='utf-8')
        for script in range(3):
            (skill / 'scripts' / f'run{script}.py').write_text('print("ok")\n', encoding='utf-8')
        (skill / 'assets' / 'templates' / 't.txt').write_text('template\n', encoding='utf-8')

    cache_root = data / 'cache' / 'no-workspace'
    cache_root.mkdir(parents=True, exist_ok=True)
    start = dt.datetime(2026, 6, 1, 8, 0, 0)
    task_id = ''
    for index in range(sessions):
        moment = start + dt.timedelta(minutes=index * 37)
        task_id = moment.strftime('%Y%m%d_%H%M%S') + f'_{index & 0xFFFF:04x}'
        cwd = cache_root / task_id
        cwd.mkdir(exist_ok=True)
        write_session(data / 'projects' / cwd_hash(cwd), task_id, cwd, moment, f'task {index}', True,
                      'nightly' if index >= sessions - grouped else '')

    # The workspace sits inside the fake home: the project chain is walked up to
    # the home directory, and must not reach the real one.
    workspace = profile / 'work' / 'ws1'
    workspace.mkdir(parents=True, exist_ok=True)
    workspace_hash = cwd_hash(workspace)
    session_id = ''
    for index in range(40):
        moment = start + dt.timedelta(hours=index * 5)
        session_id = moment.strftime('%Y%m%d_%H%M%S') + f'_w{index:03x}'
        write_session(data / 'projects' / workspace_hash, session_id, workspace, moment,
                      f'workspace session {index}', False)
    (data / 'projects' / workspace_hash / 'workspace.json').write_text(json.dumps({
        'cwd': str(workspace), 'name': 'ws1', 'desktop_visible': True}), encoding='utf-8')
    fixture = {'profile': str(profile), 'workspace': str(workspace), 'workspace_hash': workspace_hash,
               'workspace_session': session_id, 'task': task_id}
    (root / 'fixture.json').write_text(json.dumps(fixture, indent=2), encoding='utf-8')
    return fixture


def call(url: str, method: str = 'GET', body=None):
    data = None if body is None else json.dumps(body).encode('utf-8')
    request = urllib.request.Request(url, data=data, method=method,
                                     headers={'Content-Type': 'application/json'})
    started = time.perf_counter()
    try:
        with urllib.request.urlopen(request, timeout=600) as response:
            payload, status = response.read(), response.status
    except urllib.error.HTTPError as error:
        payload, status = error.read(), error.code
    return (time.perf_counter() - started) * 1000.0, status, payload


def run(binary: Path, root: Path, fixture: dict):
    profile, workspace = Path(fixture['profile']), Path(fixture['workspace'])
    env = {**os.environ, 'HOME': str(profile), 'USERPROFILE': str(profile),
           'APPDATA': str(profile / 'AppData'), 'LOCALAPPDATA': str(profile / 'AppData'),
           'NO_PROXY': '127.0.0.1,localhost', 'HTTP_PROXY': '', 'HTTPS_PROXY': '', 'ALL_PROXY': ''}
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        port = listener.getsockname()[1]
    base = f'http://127.0.0.1:{port}'
    with (root / 'daemon.log').open('wb') as log:
        daemon = subprocess.Popen(
            [str(binary), 'daemon', '--foreground', f'--port={port}', f'--cwd={workspace}',
             f'--run-dir={root / "run"}'],
            cwd=workspace, env=env, stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 90
            while True:
                try:
                    with urllib.request.urlopen(base + '/api/health', timeout=1) as response:
                        if response.status == 200:
                            break
                except OSError:
                    if daemon.poll() is not None or time.monotonic() > deadline:
                        raise SystemExit(f'daemon failed to start, see {root / "daemon.log"}')
                    time.sleep(.1)

            def measure(name, path, method='GET', body=None, repeat=3):
                payload = b''
                for index in range(repeat):
                    ms, status, payload = call(base + path, method, body)
                    print(f'{name:<40} run{index + 1} {ms:9.1f} ms  status={status} bytes={len(payload)}',
                          flush=True)
                return payload

            ws = fixture['workspace_hash']
            # The first request of each kind is the "just started" cost. The sidebar asks for
            # the displayed batch of tasks (five rows) and repeats that every five seconds with
            # the fingerprint of its last answer; only name order still loads every task.
            tasks = json.loads(measure('task list (first 5)', '/api/session-sidebar?limit=5'))
            revision = tasks.get('revision', '') if isinstance(tasks, dict) else ''
            if revision:
                measure('task list (unchanged poll)', f'/api/session-sidebar?limit=5&if_revision={revision}')
            measure('task list (first 5, recent order)', '/api/session-sidebar?limit=5&sort=recent', repeat=2)
            measure('task list (all rows, name order)', '/api/session-sidebar', repeat=2)
            measure('workspace list (first 5)', f'/api/workspaces/{ws}/session-sidebar?limit=5', repeat=2)
            measure('skills', '/api/skills')
            measure('slash commands', f'/api/commands?workspace={ws}')
            sid = fixture['workspace_session']
            measure('open session: history', f'/api/sessions/{sid}/messages?limit=200&workspace={ws}', repeat=2)
            measure('open session: resume', f'/api/workspaces/{ws}/sessions/{sid}/resume', 'POST', {}, repeat=2)
            measure('open task: resume', f'/api/sessions/{fixture["task"]}/resume', 'POST', {}, repeat=2)
            # An id that is not a no-workspace session: the lookup must not probe every directory.
            measure('history of unknown id', '/api/sessions/20200101_000000_dead/messages?limit=200', repeat=2)
            measure('flat session list', '/api/sessions', repeat=2)
        finally:
            daemon.terminate()
            try:
                daemon.wait(timeout=15)
            except subprocess.TimeoutExpired:
                daemon.kill()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--binary', required=True, type=Path)
    parser.add_argument('--sessions', type=int, default=3000)
    parser.add_argument('--skills', type=int, default=400)
    parser.add_argument('--grouped', type=int, default=0,
                        help='how many of the tasks are runs of one scheduled task (one sidebar group)')
    parser.add_argument('--root', type=Path, help='keep the fixture here and reuse it when present')
    args = parser.parse_args()
    binary = args.binary.resolve()
    if args.root:
        root = args.root.resolve()
        root.mkdir(parents=True, exist_ok=True)
        marker = root / 'fixture.json'
        fixture = json.loads(marker.read_text(encoding='utf-8')) if marker.exists() \
            else build_fixture(root, args.sessions, args.skills, args.grouped)
        run(binary, root, fixture)
        return
    # A short real path avoids MAX_PATH trouble: each session adds two directory levels.
    with tempfile.TemporaryDirectory(prefix='ace-scale-', dir=binary.anchor if os.name == 'nt' else None) as temporary:
        root = Path(temporary).resolve()
        run(binary, root, build_fixture(root, args.sessions, args.skills, args.grouped))


if __name__ == '__main__':
    main()
