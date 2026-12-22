#!/usr/bin/env python3
"""Measure what a large number of scheduled tasks costs the daemon.

Builds an isolated profile (fake home) with N scheduled tasks and R past runs
each, starts the given daemon against it with a local fake model, and reports:

  page     the list request the Scheduled tasks page repeats every 2 seconds
  idle     CPU time the scheduler spends while nothing is due
  burst    M tasks due at the same moment: time to finish, memory and threads
           before / after, and how slow other requests get meanwhile
  sidebar  the sidebar list after the burst, when the finished runs are behind it
  cleanup  how long the next run waits behind a task that keeps 3 sessions and has
           a long history: H sessions already archived, then H / 4 still to archive

    python -I tests/scripts/scheduled_tasks_bench.py --binary <acecode>
        [--tasks 1000] [--runs 20] [--burst 100] [--history 2000]
        [--only page,idle,burst,cleanup]

Needs psutil. Nothing outside the temporary fixture is read or written, and the
whole script finishes in about a minute with the defaults.
"""
import argparse
import contextlib
import datetime as dt
import importlib.util
import json
import os
from pathlib import Path
import sqlite3
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
import uuid

import psutil


def load(name):
    spec = importlib.util.spec_from_file_location(name, Path(__file__).resolve().with_name(name + '.py'))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


scale = load('scale_bench')
tools = load('scheduled_task_tools_acceptance_test')


class Daemon:
    def __init__(self, binary: Path, root: Path, model_port: int):
        self.root = root
        self.profile = root / 'profile'
        self.data = self.profile / '.acecode'
        self.data.mkdir(parents=True)
        (self.profile / 'AppData').mkdir()
        # Inside the fake home: the project chain is walked up to the home directory.
        self.workspace = self.profile / 'work' / 'ws1'
        self.workspace.mkdir(parents=True)
        (self.data / 'config.json').write_text(json.dumps({
            'saved_models': [{'name': 'main', 'provider': 'openai',
                              'base_url': f'http://127.0.0.1:{model_port}/v1',
                              'api_key': 'fixture', 'model': 'main-model'}],
            'default_model_name': 'main', 'sandbox': {'enabled': False},
            'migrations': {'disable_sandbox_once': True}, 'network': {'proxy_mode': 'off'},
            'web_ui': {'home_intent_prompts': False, 'follow_up_prompts': False}}), encoding='utf-8')
        self.binary, self.process, self.url = binary, None, ''

    def start(self):
        env = {**os.environ, 'HOME': str(self.profile), 'USERPROFILE': str(self.profile),
               'APPDATA': str(self.profile / 'AppData'), 'LOCALAPPDATA': str(self.profile / 'AppData'),
               'NO_PROXY': '127.0.0.1,localhost', 'HTTP_PROXY': '', 'HTTPS_PROXY': '', 'ALL_PROXY': ''}
        port = tools.free_port()
        self.url = f'http://127.0.0.1:{port}'
        with (self.root / 'daemon.log').open('ab') as log:
            self.process = subprocess.Popen(
                [str(self.binary), 'daemon', '--foreground', f'--port={port}', f'--cwd={self.workspace}',
                 f'--run-dir={self.root / "run"}'],
                cwd=self.workspace, env=env, stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 60
        while True:
            try:
                if scale.call(self.url + '/api/health')[1] == 200:
                    break
            except OSError:
                pass
            if self.process.poll() is not None or time.monotonic() > deadline:
                raise SystemExit(f'daemon failed to start, see {self.root / "daemon.log"}')
            time.sleep(.1)
        self.ps = psutil.Process(self.process.pid)

    def stop(self):
        if not self.process:
            return
        self.process.terminate()
        try:
            self.process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            self.process.kill()
        self.process = None

    def usage(self):
        memory = self.ps.memory_info()
        return self.ps.num_threads(), getattr(memory, 'private', memory.rss) / 1048576

    def cpu(self):
        times = self.ps.cpu_times()
        return times.user + times.system

    @contextlib.contextmanager
    def db(self):
        path = next(self.data.glob('scheduled*loops.sqlite3'))
        with contextlib.closing(sqlite3.connect(path, timeout=30)) as connection:
            connection.execute('PRAGMA foreign_keys=ON')
            yield connection
            connection.commit()


def rows(connection, table):
    return [row[1] for row in connection.execute(f'PRAGMA table_info({table})')]


def fill(daemon: Daemon, tasks: int, runs: int, prompt_bytes: int):
    """Clone one task created through the API, so the stored rows are the daemon's own."""
    _, status, payload = scale.call(daemon.url + '/api/loops', 'POST', {
        'name': 'template', 'prompt': 'x' * prompt_bytes, 'model_name': 'main', 'permission_mode': 'yolo',
        'schedule': {'kind': 'period', 'period': 'daily', 'hour': 3, 'minute': 0}})
    if status != 201:
        raise SystemExit(f'cannot create a task: {status} {payload[:200]}')
    now = int(time.time() * 1000)
    with daemon.db() as db:
        columns = rows(db, 'loops')
        template = dict(zip(columns, db.execute('SELECT * FROM loops').fetchone()))
        # Far enough away that nothing becomes due by itself during the measurements.
        template['next_run_at_ms'] = now + 6 * 3600 * 1000
        db.execute('DELETE FROM loops')
        ids = [str(uuid.uuid4()) for _ in range(tasks)]
        db.executemany(f'INSERT INTO loops({",".join(columns)}) VALUES({",".join("?" * len(columns))})',
                       [[{**template, 'id': task, 'name': f'task {index}', 'created_at_ms': now + index}[c]
                         for c in columns] for index, task in enumerate(ids)])
        db.executemany(
            'INSERT INTO loop_runs(id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,status,session_id,'
            'workspace_cwd) VALUES(?,?,?,?,?,?,?,?)',
            [(str(uuid.uuid4()), task, at, at, at + 60000, 'completed', '', '')
             for task in ids for at in range(now - runs * 86400000, now, 86400000)])
    return ids


def times(daemon, path, repeat=5):
    results = [scale.call(daemon.url + path) for _ in range(repeat)]
    return statistics.median(r[0] for r in results), len(results[-1][2])


def run_states(daemon, after_ms):
    with daemon.db() as db:
        return dict(db.execute('SELECT status,COUNT(*) FROM loop_runs WHERE started_at_ms>=? GROUP BY status',
                               (after_ms,)).fetchall())


def nudge(daemon, task):
    """Wake the scheduler the way the page does (it otherwise looks every 15 seconds)."""
    scale.call(f'{daemon.url}/api/loops/{task}/enabled', 'PUT', {'enabled': False})


def measure_page(daemon):
    page = '/api/loops?summary=1&limit=50'
    revision = json.loads(scale.call(daemon.url + page)[2]).get('revision', '')
    for label, path in (('all tasks', '/api/loops'), ('first 50', page),
                        ('first 50, nothing changed', f'{page}&if_revision={revision}')):
        ms, size = times(daemon, path)
        print(f'page     {label:<30} {ms:9.1f} ms   {size / 1024:9.1f} KB', flush=True)


def measure_idle(daemon, spare):
    # Each toggle wakes the scheduler for one round; it does 200 of them in 50 idle minutes.
    before = daemon.cpu()
    started = time.perf_counter()
    for index in range(200):
        _, status, payload = scale.call(f'{daemon.url}/api/loops/{spare}/enabled', 'PUT', {'enabled': bool(index % 2)})
        if status != 200:
            raise SystemExit(f'cannot toggle a task: {status} {payload[:200]}')
        time.sleep(.02)
    print(f'idle     200 scheduler rounds           {(daemon.cpu() - before) * 1000:9.1f} ms CPU '
          f'over {time.perf_counter() - started:.1f} s', flush=True)


def measure_burst(daemon, ids, burst, settle):
    threads0, memory0 = daemon.usage()
    now = int(time.time() * 1000)
    with daemon.db() as db:
        db.executemany('UPDATE loops SET next_run_at_ms=? WHERE id=?', [(now - 1, i) for i in ids[:burst]])
    latencies, stop = [], threading.Event()

    def probe():
        while not stop.is_set():
            latencies.append(scale.call(daemon.url + '/api/session-sidebar?limit=5')[0])
            stop.wait(.1)

    prober = threading.Thread(target=probe)
    started = time.perf_counter()
    cpu0 = daemon.cpu()
    nudge(daemon, ids[-1])
    prober.start()
    peak = threads0
    while time.perf_counter() - started < 120:
        peak = max(peak, daemon.usage()[0])
        states = run_states(daemon, now)
        if sum(states.values()) >= burst and not states.get('running'):
            break
        time.sleep(.2)
    elapsed = time.perf_counter() - started
    stop.set()
    prober.join()
    cpu = daemon.cpu() - cpu0
    print(f'burst    {burst} tasks due together        {elapsed:9.1f} s     {states}  CPU {cpu:.1f} s', flush=True)
    latencies.sort()
    print(f'burst    sidebar request meanwhile      {statistics.median(latencies):9.1f} ms median '
          f'{latencies[int(len(latencies) * .95)]:9.1f} ms p95 {latencies[-1]:9.1f} ms max', flush=True)
    waited = 0
    for wait in (0, 10, settle):
        if wait < waited:
            continue
        time.sleep(wait - waited)
        waited = wait
        threads1, memory1 = daemon.usage()
        print(f'burst    {wait:3d} s after the last run       threads {threads0} -> {threads1} (peak {peak})   '
              f'memory {memory0:.0f} -> {memory1:.0f} MB', flush=True)
    ms, size = times(daemon, '/api/session-sidebar?limit=5')
    print(f'sidebar  5 rows after the burst         {ms:9.1f} ms   {size / 1024:9.1f} KB', flush=True)
    ms, size = times(daemon, '/api/workspaces')
    print(f'sidebar  GET /api/workspaces            {ms:9.1f} ms   {size / 1024:9.1f} KB', flush=True)


def measure_cleanup(daemon, task, history, archived):
    """A task with a long history; archived = the old sessions as an earlier cleanup left them."""
    label = 'archived' if archived else 'not archived'
    cache = daemon.data / 'cache' / 'no-workspace'
    start = dt.datetime(2026 if archived else 2025, 1, 1)
    now = int(time.time() * 1000)
    entries, metas = [], []
    for index in range(history):
        moment = start + dt.timedelta(minutes=30 * index)
        session = moment.strftime('%Y%m%d_%H%M%S') + f'_{index & 0xFFFF:04x}'
        cwd = cache / session
        cwd.mkdir(parents=True, exist_ok=True)
        directory = daemon.data / 'projects' / scale.cwd_hash(cwd)
        scale.write_session(directory, session, cwd, moment, f'run {index}', True, task)
        meta = directory / f'{session}.meta.json'
        metas.append(meta)
        if archived:
            body = json.loads(meta.read_text(encoding='utf-8'))
            body['archived'] = True
            meta.write_text(json.dumps(body), encoding='utf-8')
        at = now - (history - index) * 1800000
        entries.append((str(uuid.uuid4()), task, at, at, at + 60000, 'completed', session, ''))
    with daemon.db() as db:
        db.execute('UPDATE loops SET auto_archive_old_sessions=1,keep_recent_sessions=3 WHERE id=?', (task,))
        db.executemany('INSERT INTO loop_runs(id,loop_id,scheduled_at_ms,started_at_ms,finished_at_ms,status,'
                       'session_id,workspace_cwd) VALUES(?,?,?,?,?,?,?,?)', entries)
    # Two back-to-back runs: the second starts only after the first one's cleanup.
    for attempt in ('first', 'second'):
        started = time.perf_counter()
        mark = int(time.time() * 1000)
        for _ in range(2):
            scale.call(f'{daemon.url}/api/loops/{task}/run', 'POST', {})
        while time.perf_counter() - started < 120:
            with daemon.db() as db:
                begun = db.execute("SELECT COUNT(*) FROM loop_runs WHERE loop_id=? AND started_at_ms>=? "
                                   "AND session_id<>''", (task, mark)).fetchone()[0]
            if begun == 2:
                break
            time.sleep(.02)
        print(f'cleanup  next run waited ({attempt:<6})         {(time.perf_counter() - started) * 1000:9.1f} ms   '
              f'{history} past runs, {label}', flush=True)
        if attempt == 'first' and not archived:
            left = lambda: sum(not json.loads(meta.read_text(encoding='utf-8')).get('archived') for meta in metas)
            while (remaining := left()) > 1 and time.perf_counter() - started < 120:
                time.sleep(.2)
            print(f'cleanup  all archived after             {(time.perf_counter() - started) * 1000:9.1f} ms   '
                  f'{remaining} left visible', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--binary', required=True, type=Path)
    parser.add_argument('--tasks', type=int, default=1000)
    parser.add_argument('--runs', type=int, default=20)
    parser.add_argument('--burst', type=int, default=100)
    parser.add_argument('--settle', type=int, default=0,
                        help='also look at threads and memory this many seconds after the burst '
                             '(finished sessions leave memory after about two minutes)')
    parser.add_argument('--history', type=int, default=2000)
    parser.add_argument('--prompt-bytes', type=int, default=1500)
    parser.add_argument('--only', default='page,idle,burst,cleanup')
    parser.add_argument('--keep', type=Path, help='use this directory and leave the fixture and log there')
    args = parser.parse_args()
    parts = set(args.only.split(','))
    binary = args.binary.resolve()

    model = ThreadingHTTPServer(('127.0.0.1', 0), tools.FakeModel)
    model.daemon_threads = True
    threading.Thread(target=model.serve_forever, daemon=True).start()

    def work(root):
        daemon = Daemon(binary, root, model.server_address[1])
        try:
            daemon.start()
            ids = fill(daemon, args.tasks, args.runs, args.prompt_bytes)
            daemon.stop()
            daemon.start()
            print(f'fixture  {args.tasks} tasks, {args.tasks * args.runs} past runs, threads and memory at start '
                  '%d / %.0f MB' % daemon.usage(), flush=True)
            if 'page' in parts:
                measure_page(daemon)
            if 'idle' in parts:
                measure_idle(daemon, ids[-1])
            if 'burst' in parts:
                measure_burst(daemon, ids, min(args.burst, args.tasks - 3), args.settle)
            if 'cleanup' in parts:
                measure_cleanup(daemon, ids[-2], args.history, True)
                measure_cleanup(daemon, ids[-3], args.history // 4, False)
        finally:
            daemon.stop()

    if args.keep:
        args.keep.mkdir(parents=True)
        work(args.keep.resolve())
    else:
        # A short real path avoids MAX_PATH trouble: each session adds two directory levels.
        with tempfile.TemporaryDirectory(prefix='ace-sched-', dir=binary.anchor if os.name == 'nt' else None) as temporary:
            work(Path(temporary).resolve())
    model.shutdown()


if __name__ == '__main__':
    sys.exit(main())
