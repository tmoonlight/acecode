#!/usr/bin/env python3
"""本机 IM 通道实验室:演示 IM 服务(Python 3.8+ 标准库)。

浏览器页面经 Server-Sent Events 收消息、草稿、卡片和命令表;ACECode 的消息通道插件
(plugin/connector.py)经带口令的 /connector/* 接口转发 ACECode 的消息,并从
/connector/events 取用户在浏览器里发的消息。只监听 127.0.0.1。

    python scripts/channel_lab/server.py [--port 39123] [--runtime-dir DIR]
    python scripts/channel_lab/server.py --stop [--runtime-dir DIR]
"""
from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import secrets
import select
import socket
import socketserver
import sqlite3
import sys
import tempfile
import threading
import time
import traceback
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import parse_qs, urlsplit
from urllib.request import ProxyHandler, Request, build_opener

HERE = Path(__file__).resolve().parent
WEB_DIR = HERE / 'web'
DEFAULT_PORT = 39123
MAX_BROWSER_BODY = 64 * 1024
MAX_TEXT_BYTES = 32 * 1024
MAX_FRAME_BODY = 2 * 1024 * 1024
MAX_FILE_BYTES = 25 * 1024 * 1024
HISTORY_PAGE = 200
PING_SECONDS = 15
OUTBOX_TTL = 60          # 连接程序断开期间发的消息,最多留这么久等它连回来
DRAFT_TTL = 600          # 这么久没有新片段的草稿当作已放弃
MAX_QUEUED_EVENTS = 2000  # 浏览器读得太慢时断开它,让它重连拿快照
HTTP = build_opener(ProxyHandler({}))
STATIC = {
    '/': ('index.html', 'text/html; charset=utf-8'),
    '/index.html': ('index.html', 'text/html; charset=utf-8'),
    '/app.js': ('app.js', 'text/javascript; charset=utf-8'),
    '/style.css': ('style.css', 'text/css; charset=utf-8'),
}
SECURITY_HEADERS = (
    ('X-Content-Type-Options', 'nosniff'),
    ('Referrer-Policy', 'no-referrer'),
    ('X-Frame-Options', 'DENY'),
    ('Content-Security-Policy',
     "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; connect-src 'self'; "
     "object-src 'none'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'"),
)
CLIENT_ID = re.compile(r'^[A-Za-z0-9_-]{1,64}$')
STORED_FILE = re.compile(r'^[A-Za-z0-9_-]{16}(\.[a-z0-9]{1,8})?$')


def default_runtime_dir():
    return Path(tempfile.gettempdir()) / 'acecode-channel-lab'


def now_ms():
    return int(time.time() * 1000)


class ApiError(Exception):
    def __init__(self, message, status=400):
        super().__init__(message)
        self.status = status


def text_field(data, key, limit, required=True, allow_empty=False):
    value = data.get(key)
    if value is None and not required:
        return None
    if not isinstance(value, str) or (not allow_empty and not value.strip()):
        raise ApiError('%s 必须是非空字符串' % key)
    if len(value.encode('utf-8')) > limit:
        raise ApiError('%s 超过 %d 字节' % (key, limit), 413)
    return value


def sniff_image(data):
    """只认这几种位图:它们才按图片直接显示,其它文件一律当附件下载。"""
    if data.startswith(b'\x89PNG\r\n\x1a\n'):
        return 'image/png', 'png'
    if data.startswith(b'\xff\xd8\xff'):
        return 'image/jpeg', 'jpg'
    if data[:6] in (b'GIF87a', b'GIF89a'):
        return 'image/gif', 'gif'
    if data[:4] == b'RIFF' and data[8:12] == b'WEBP':
        return 'image/webp', 'webp'
    if data[:2] == b'BM':
        return 'image/bmp', 'bmp'
    return None


def peer_closed(sock):
    """事件流只写不读:对端关掉连接时套接字会变成可读,读到 0 字节。"""
    try:
        readable, _, _ = select.select([sock], [], [], 0)
        if not readable:
            return False
        return sock.recv(1, socket.MSG_PEEK) == b''
    except (OSError, ValueError):
        return True


class Subscriber:
    def __init__(self):
        self.items = deque()
        self.closed = False


class Lab:
    """演示 IM 的全部状态。所有改动与广播都在 self.lock 里做,保证顺序一致。"""

    def __init__(self, runtime):
        self.runtime = runtime
        self.files_dir = runtime / 'files'
        self.files_dir.mkdir(parents=True, exist_ok=True)
        self.lock = threading.RLock()
        self.changed = threading.Condition(self.lock)
        # 文件名带版本:同一个运行目录里可能还留着旧版实验室的 history.sqlite3(表结构不同)。
        self.db = sqlite3.connect(str(runtime / 'chat-v2.sqlite3'), check_same_thread=False)
        self.db.row_factory = sqlite3.Row
        with self.db:
            self.db.execute('''CREATE TABLE IF NOT EXISTS messages (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                sender TEXT NOT NULL,
                kind TEXT NOT NULL,
                created_ms INTEGER NOT NULL,
                body TEXT NOT NULL,
                card_id TEXT,
                client_id TEXT UNIQUE)''')
            self.db.execute('CREATE INDEX IF NOT EXISTS messages_card ON messages(card_id)')
            self.db.execute('CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT NOT NULL)')
        self.instance = self.meta('instance')
        if not self.instance:
            self.instance = secrets.token_hex(4)
            self.set_meta('instance', self.instance)
        try:
            self.commands = json.loads(self.meta('commands') or '[]')
        except ValueError:
            self.commands = []
        self.token = secrets.token_urlsafe(32)
        self.url = ''
        self.hosts = set()
        self.origins = set()
        self.browsers = set()
        self.drafts = {}
        self.outbox = deque()
        self.connector_gen = 0
        self.connector_live = 0
        self.connector_name = ''
        self.connector_plain = False
        self.typing = False
        self.stopping = False
        self.shutdown_requested = threading.Event()

    # ---- 基础 ----

    def set_port(self, port):
        self.url = 'http://127.0.0.1:%d' % port
        self.hosts = {'127.0.0.1:%d' % port, 'localhost:%d' % port}
        self.origins = {'http://' + host for host in self.hosts}

    def meta(self, key):
        row = self.db.execute('SELECT value FROM meta WHERE key=?', (key,)).fetchone()
        return row['value'] if row else ''

    def set_meta(self, key, value):
        with self.db:
            self.db.execute('INSERT OR REPLACE INTO meta (key, value) VALUES (?, ?)', (key, value))

    def stop(self):
        with self.lock:
            self.stopping = True
            self.changed.notify_all()

    def close(self):
        with self.lock:
            self.db.close()

    def publish(self, event, data):
        """调用方持有 self.lock。"""
        for sub in list(self.browsers):
            if len(sub.items) >= MAX_QUEUED_EVENTS:
                sub.closed = True
            else:
                sub.items.append((event, data))
        self.changed.notify_all()

    @staticmethod
    def row_message(row):
        message = json.loads(row['body'])
        message.update(id=row['id'], sender=row['sender'], kind=row['kind'], created_ms=row['created_ms'])
        return message

    def insert(self, sender, kind, body, card_id=None, client_id=None):
        created = now_ms()
        with self.db:
            cursor = self.db.execute(
                'INSERT INTO messages (sender, kind, created_ms, body, card_id, client_id) VALUES (?,?,?,?,?,?)',
                (sender, kind, created, json.dumps(body, ensure_ascii=False), card_id, client_id))
        message = dict(body)
        message.update(id=cursor.lastrowid, sender=sender, kind=kind, created_ms=created)
        return message

    def history(self, before=0, limit=HISTORY_PAGE):
        limit = max(1, min(int(limit), 500))
        with self.lock:
            rows = self.db.execute(
                'SELECT * FROM messages WHERE (?=0 OR id<?) ORDER BY id DESC LIMIT ?',
                (before, before, limit + 1)).fetchall()
        has_more = len(rows) > limit
        return [self.row_message(row) for row in reversed(rows[:limit])], has_more

    def connector_state(self):
        return {'online': bool(self.connector_live), 'name': self.connector_name, 'plain': self.connector_plain}

    def public_drafts(self):
        cutoff = time.time() - DRAFT_TTL
        for stream_id in [sid for sid, draft in self.drafts.items() if draft['touched'] < cutoff]:
            del self.drafts[stream_id]
        return [{'stream_id': d['stream_id'], 'text': d['text'], 'next_seq': d['next_seq'],
                 'length': d['length'], 'stalled': d['stalled']} for d in self.drafts.values()]

    def state(self):
        with self.lock:
            return {'instance': self.instance, 'connector': self.connector_state(), 'commands': self.commands,
                    'drafts': self.public_drafts(), 'typing': self.typing}

    def snapshot(self):
        with self.lock:
            messages, has_more = self.history()
            snapshot = self.state()
            snapshot.update(messages=messages, has_more=has_more)
            return snapshot

    # ---- 浏览器 ----

    def browser_send(self, data):
        text = text_field(data, 'text', MAX_TEXT_BYTES)
        client_id = data.get('client_id')
        if not isinstance(client_id, str) or not CLIENT_ID.match(client_id):
            raise ApiError('client_id 格式不对')
        action = data.get('card_action')
        body = {'text': text}
        if action is not None:
            if not isinstance(action, dict):
                raise ApiError('card_action 必须是对象')
            card_id = text_field(action, 'card_id', 128)
            action_id = text_field(action, 'action_id', 128, allow_empty=True)
            label = data.get('label') if isinstance(data.get('label'), str) else ''
            body['action'] = {'card_id': card_id, 'action_id': action_id, 'label': label[:200]}
        with self.lock:
            row = self.db.execute('SELECT id FROM messages WHERE client_id=?', (client_id,)).fetchone()
            if row:
                return {'ok': True, 'id': row['id'], 'duplicate': True}
            if not self.connector_live:
                raise ApiError('ACECode 未连接', 409)
            message = self.insert('me', 'text', body, client_id=client_id)
            self.outbox.append((time.time(), message))
            self.publish('message', message)
            return {'ok': True, 'id': message['id']}

    # ---- 连接程序的事件流 ----

    def connector_attach(self, takeover):
        with self.lock:
            if self.connector_live and not takeover:
                raise ApiError('另一个连接程序正在使用演示 IM', 409)
            self.connector_gen += 1
            self.connector_live = self.connector_gen
            cutoff = time.time() - OUTBOX_TTL
            self.outbox = deque(item for item in self.outbox if item[0] >= cutoff)
            self.publish('connector', self.connector_state())
            return self.connector_gen

    def connector_detach(self, gen):
        with self.lock:
            if self.connector_live == gen:
                self.connector_live = 0
                self.typing = False
                self.publish('connector', self.connector_state())

    def connector_next(self, gen, timeout):
        """返回 (状态, 消息):replaced 被新连接接管,closed 连接程序已道别,stop 服务在停。"""
        with self.lock:
            for attempt in range(2):
                if self.stopping:
                    return 'stop', None
                if self.connector_gen != gen:
                    return 'replaced', None
                if self.connector_live != gen:
                    return 'closed', None
                if self.outbox:
                    return 'message', self.outbox.popleft()[1]
                if not attempt:
                    self.changed.wait(timeout)
            return 'idle', None

    def connector_requeue(self, message):
        with self.lock:
            self.outbox.appendleft((time.time(), message))

    # ---- 连接程序转来的帧 ----

    def connector_frame(self, frame):
        kind = frame.get('type')
        with self.lock:
            handler = getattr(self, 'frame_' + kind, None) if isinstance(kind, str) and kind.isidentifier() else None
            if handler is None:
                raise ApiError('未知的帧类型', 400)
            return handler(frame)

    def frame_hello(self, frame):
        name = frame.get('name')
        self.connector_name = name[:64] if isinstance(name, str) else ''
        self.connector_plain = bool(frame.get('plain'))
        if isinstance(frame.get('commands'), list):
            self.store_commands(frame['commands'])
        # 新的连接程序进程:上一个进程留下的草稿不会再有结果了。
        for stream_id in list(self.drafts):
            del self.drafts[stream_id]
            self.publish('discard', {'stream_id': stream_id, 'reason': 'ended'})
        self.publish('connector', self.connector_state())
        return {'ok': True}

    def frame_bye(self, frame):
        connection = frame.get('connection')
        if isinstance(connection, int) and connection and connection == self.connector_live:
            self.connector_live = 0
            self.typing = False
            self.publish('connector', self.connector_state())
        return {'ok': True}

    def frame_text(self, frame):
        text = text_field(frame, 'text', MAX_FRAME_BODY, allow_empty=True)
        body = {'text': text}
        stream_id = frame.get('stream_id')
        if isinstance(stream_id, str) and stream_id:
            body['stream_id'] = stream_id[:128]
            self.drafts.pop(body['stream_id'], None)
        if isinstance(frame.get('reply_to'), int):
            body['reply_to'] = frame['reply_to']
        message = self.insert('ace', 'text', body)
        self.publish('message', message)
        return {'ok': True, 'id': message['id']}

    def frame_delta(self, frame):
        stream_id = text_field(frame, 'stream_id', 128)
        seq, offset, text = frame.get('seq'), frame.get('offset'), frame.get('text')
        if not isinstance(seq, int) or not isinstance(offset, int) or not isinstance(text, str):
            raise ApiError('stream_delta 字段不对')
        draft = self.drafts.get(stream_id)
        if draft is None:
            draft = {'stream_id': stream_id, 'text': '', 'next_seq': 1, 'length': 0, 'stalled': False}
            self.drafts[stream_id] = draft
        draft['touched'] = time.time()
        # 与页面相同的规则:seq 接不上或 offset 对不上就停下,等最终的 send_text。
        if not draft['stalled']:
            if seq == draft['next_seq'] and offset == draft['length']:
                draft['text'] += text
                draft['next_seq'] += 1
                draft['length'] += len(text)
            else:
                draft['stalled'] = True
        self.publish('delta', {'stream_id': stream_id, 'seq': seq, 'offset': offset, 'text': text})
        return {'ok': True}

    def frame_discard(self, frame):
        stream_id = text_field(frame, 'stream_id', 128)
        self.drafts.pop(stream_id, None)
        reason = frame.get('reason') if isinstance(frame.get('reason'), str) else ''
        self.publish('discard', {'stream_id': stream_id, 'reason': reason})
        return {'ok': True}

    def frame_card(self, frame):
        card = frame.get('card')
        if not isinstance(card, dict) or not isinstance(card.get('type'), str):
            raise ApiError('card 必须是带 type 的对象')
        card_id = text_field(card, 'id', 128)
        body = {'card': card}
        if isinstance(frame.get('reply_to'), int):
            body['reply_to'] = frame['reply_to']
        message = self.insert('ace', 'card', body, card_id=card_id)
        self.publish('message', message)
        return {'ok': True, 'id': message['id']}

    def frame_card_update(self, frame):
        card_id = text_field(frame, 'card_id', 128)
        row = self.db.execute('SELECT * FROM messages WHERE card_id=? ORDER BY id DESC LIMIT 1',
                              (card_id,)).fetchone()
        if row is None:
            raise ApiError('卡片不存在', 404)
        body = json.loads(row['body'])
        body['state'] = frame.get('state') if isinstance(frame.get('state'), str) else 'closed'
        body['state_text'] = frame.get('text') if isinstance(frame.get('text'), str) else ''
        with self.db:
            self.db.execute('UPDATE messages SET body=? WHERE id=?', (json.dumps(body, ensure_ascii=False), row['id']))
        self.publish('card_update', {'id': row['id'], 'card_id': card_id,
                                     'state': body['state'], 'state_text': body['state_text']})
        return {'ok': True}

    def frame_commands(self, frame):
        commands = frame.get('commands')
        if not isinstance(commands, list):
            raise ApiError('commands 必须是数组')
        self.store_commands(commands)
        return {'ok': True}

    def store_commands(self, commands):
        self.commands = [item for item in commands if isinstance(item, dict)][:500]
        self.set_meta('commands', json.dumps(self.commands, ensure_ascii=False))
        self.publish('commands', {'commands': self.commands})

    def frame_typing(self, frame):
        self.typing = bool(frame.get('on'))
        self.publish('typing', {'on': self.typing})
        return {'ok': True}

    def connector_file(self, data, query):
        name = (query.get('name') or ['file'])[0].replace('\\', '/').split('/')[-1][:200] or 'file'
        mime = (query.get('mime') or [''])[0][:100]
        image = sniff_image(data)
        if image:
            mime, ext = image
        else:
            match = re.search(r'\.([A-Za-z0-9]{1,8})$', name)
            ext = match.group(1).lower() if match else ''
        stored = secrets.token_urlsafe(12) + ('.' + ext if ext else '')
        (self.files_dir / stored).write_bytes(data)
        body = {'file': {'name': name, 'mime': mime or 'application/octet-stream', 'url': '/files/' + stored,
                         'size': len(data), 'image': bool(image)}}
        reply_to = (query.get('reply_to') or [''])[0]
        if reply_to.isdigit():
            body['reply_to'] = int(reply_to)
        with self.lock:
            message = self.insert('ace', 'file', body)
            self.publish('message', message)
        return {'ok': True, 'id': message['id']}


class Handler(BaseHTTPRequestHandler):
    server_version = 'ChannelLab/1'

    def setup(self):
        super().setup()
        self.connection.settimeout(30)

    def log_message(self, *_):
        pass

    @property
    def lab(self):
        return self.server.lab

    # ---- 响应 ----

    def send_body(self, body, content_type, status=200, headers=()):
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', 'no-store')
        for key, value in SECURITY_HEADERS + tuple(headers):
            self.send_header(key, value)
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def send_json(self, value, status=200):
        self.send_body(json.dumps(value, ensure_ascii=False).encode('utf-8'), 'application/json; charset=utf-8', status)

    def start_stream(self):
        self.close_connection = True
        self.send_response(200)
        self.send_header('Content-Type', 'text/event-stream; charset=utf-8')
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Accel-Buffering', 'no')
        for key, value in SECURITY_HEADERS:
            self.send_header(key, value)
        self.end_headers()

    def write_event(self, event, data):
        payload = json.dumps(data, ensure_ascii=False, separators=(',', ':'))
        self.wfile.write(('event: %s\ndata: %s\n\n' % (event, payload)).encode('utf-8'))
        self.wfile.flush()

    # ---- 校验 ----

    def check_host(self):
        if self.headers.get('Host', '') not in self.lab.hosts:
            raise ApiError('invalid host', 403)

    def check_browser(self):
        origin = self.headers.get('Origin')
        if origin is not None and origin not in self.lab.origins:
            raise ApiError('cross-origin request denied', 403)
        if self.headers.get('Sec-Fetch-Site') == 'cross-site':
            raise ApiError('cross-site request denied', 403)

    def check_token(self):
        # 连接程序不是浏览器,不会带 Origin;带了说明是网页在冒充。
        if self.headers.get('Origin') is not None:
            raise ApiError('connector endpoints are not for browsers', 403)
        if not hmac.compare_digest(self.headers.get('X-Lab-Token', ''), self.lab.token):
            raise ApiError('invalid token', 403)

    def read_body(self, limit, json_body=True):
        try:
            length = int(self.headers.get('Content-Length') or '0')
        except ValueError:
            raise ApiError('invalid Content-Length')
        if length <= 0 or length > limit:
            raise ApiError('请求体大小不对', 413)
        if json_body and self.headers.get_content_type() != 'application/json':
            raise ApiError('application/json required', 415)
        data = self.rfile.read(length)
        if not json_body:
            return data
        value = json.loads(data.decode('utf-8'))
        if not isinstance(value, dict):
            raise ApiError('JSON object required')
        return value

    # ---- 路由 ----

    def do_GET(self):
        self.dispatch(False)

    def do_HEAD(self):
        self.dispatch(False)

    def do_POST(self):
        self.dispatch(True)

    def dispatch(self, post):
        try:
            self.check_host()
            parsed = urlsplit(self.path)
            route, query = parsed.path, parse_qs(parsed.query)
            if route.startswith('/connector/') or route == '/admin/shutdown':
                self.check_token()
                return self.connector_route(route, query, post)
            self.check_browser()
            if post:
                if route == '/api/messages':
                    return self.send_json(self.lab.browser_send(self.read_body(MAX_BROWSER_BODY)))
                raise ApiError('not found', 404)
            if route in STATIC:
                name, mime = STATIC[route]
                return self.send_body((WEB_DIR / name).read_bytes(), mime)
            if route == '/favicon.ico':
                return self.send_body(b'', 'image/x-icon', 204)
            if route.startswith('/files/'):
                return self.send_file(route[len('/files/'):])
            if route == '/api/health':
                return self.send_json({'ok': True, 'service': 'acecode-channel-lab'})
            if route == '/api/state':
                return self.send_json(self.lab.state())
            if route == '/api/history':
                before = int((query.get('before') or ['0'])[0])
                limit = int((query.get('limit') or [str(HISTORY_PAGE)])[0])
                messages, has_more = self.lab.history(before, limit)
                return self.send_json({'messages': messages, 'has_more': has_more})
            if route == '/api/events':
                return self.browser_events()
            raise ApiError('not found', 404)
        except ApiError as exc:
            self.safe_json({'error': str(exc)}, exc.status)
        except (ValueError, UnicodeError):
            self.safe_json({'error': 'invalid JSON or parameter'}, 400)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except Exception:
            traceback.print_exc()
            self.safe_json({'error': '服务内部错误'}, 500)

    def safe_json(self, value, status):
        try:
            self.send_json(value, status)
        except OSError:
            pass

    def connector_route(self, route, query, post):
        if not post and route == '/connector/events':
            return self.connector_events(query)
        if post and route == '/connector/frames':
            return self.send_json(self.lab.connector_frame(self.read_body(MAX_FRAME_BODY)))
        if post and route == '/connector/files':
            return self.send_json(self.lab.connector_file(self.read_body(MAX_FILE_BYTES, False), query))
        if post and route == '/admin/shutdown':
            # 由 serve() 收尾:先停 lab.py 启动的 daemon(演示 IM 还在服务),再关服务。
            self.send_json({'ok': True})
            self.lab.shutdown_requested.set()
            return None
        raise ApiError('not found', 404)

    def send_file(self, stored):
        if not STORED_FILE.match(stored):
            raise ApiError('not found', 404)
        path = self.lab.files_dir / stored
        if not path.is_file():
            raise ApiError('not found', 404)
        data = path.read_bytes()
        image = sniff_image(data)
        if image:
            return self.send_body(data, image[0])
        return self.send_body(data, 'application/octet-stream', headers=(('Content-Disposition', 'attachment'),))

    def browser_events(self):
        lab = self.lab
        sub = Subscriber()
        with lab.lock:
            snapshot = lab.snapshot()
            lab.browsers.add(sub)
        try:
            self.start_stream()
            self.wfile.write(b'retry: 1500\n\n')
            self.write_event('snapshot', snapshot)
            last = time.monotonic()
            while True:
                with lab.lock:
                    if not sub.items and not sub.closed and not lab.stopping:
                        lab.changed.wait(1.0)
                    items = list(sub.items)
                    sub.items.clear()
                    done = sub.closed or lab.stopping
                for event, data in items:
                    self.write_event(event, data)
                    last = time.monotonic()
                if done:
                    break
                if time.monotonic() - last >= PING_SECONDS:
                    self.wfile.write(b': ping\n\n')
                    self.wfile.flush()
                    last = time.monotonic()
                if peer_closed(self.connection):
                    break
        except (OSError, ValueError):
            pass
        finally:
            with lab.lock:
                lab.browsers.discard(sub)

    def connector_events(self, query):
        lab = self.lab
        gen = lab.connector_attach((query.get('takeover') or ['0'])[0] == '1')
        try:
            self.start_stream()
            self.write_event('ready', {'connection': gen, 'instance': lab.instance})
            last = time.monotonic()
            while True:
                state, message = lab.connector_next(gen, 0.5)
                if state in ('stop', 'closed'):
                    break
                if state == 'replaced':
                    self.write_event('replaced', {})
                    break
                if state == 'message':
                    try:
                        self.write_event('message', dict(message, instance=lab.instance))
                    except (OSError, ValueError):
                        lab.connector_requeue(message)
                        raise
                    last = time.monotonic()
                elif time.monotonic() - last >= PING_SECONDS:
                    self.wfile.write(b': ping\n\n')
                    self.wfile.flush()
                    last = time.monotonic()
                if peer_closed(self.connection):
                    break
        except (OSError, ValueError):
            pass
        finally:
            lab.connector_detach(gen)


class LabHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    # Windows 上 SO_REUSEADDR 会让第二个进程也绑上同一个端口;改用独占绑定,端口被占时才会换端口。
    allow_reuse_address = os.name != 'nt'
    allow_reuse_port = False

    def server_bind(self):
        if os.name == 'nt' and hasattr(socket, 'SO_EXCLUSIVEADDRUSE'):
            self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        # 不调 HTTPServer.server_bind:它会做一次反向域名解析,有的机器上要等好几秒。
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name, self.server_port = host, port


def make_server(lab, port):
    last = None
    for candidate in ([port, 0] if port else [0]):
        try:
            httpd = LabHTTPServer(('127.0.0.1', candidate), Handler)
        except OSError as exc:
            last = exc
            continue
        httpd.lab = lab
        lab.set_port(httpd.server_port)
        return httpd
    raise last


def acquire_lock(runtime):
    """每个运行目录只允许一个实例,免得两个服务抢同一份历史。"""
    handle = (runtime / 'server.lock').open('a+b')
    try:
        if os.name == 'nt':
            import msvcrt
            handle.seek(0)
            if handle.read(1) == b'':
                handle.write(b'0')
                handle.flush()
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        handle.close()
        return None
    return handle


def read_server_info(runtime):
    try:
        info = json.loads((runtime / 'server.json').read_text(encoding='utf-8'))
        if isinstance(info, dict) and isinstance(info.get('url'), str) and isinstance(info.get('token'), str):
            return info
    except (OSError, ValueError):
        pass
    return None


def write_json(path, value):
    tmp = path.with_name(path.name + '.tmp')
    tmp.write_text(json.dumps(value, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    os.replace(str(tmp), str(path))


def request_stop(runtime):
    info = read_server_info(runtime)
    if not info:
        print('没有找到正在运行的演示 IM(运行目录 %s)。' % runtime)
        return 1
    request = Request(info['url'] + '/admin/shutdown', data=b'{}', method='POST',
                      headers={'Content-Type': 'application/json', 'X-Lab-Token': info['token']})
    try:
        with HTTP.open(request, timeout=10) as response:
            response.read()
    except (HTTPError, URLError, OSError) as exc:
        print('演示 IM 没有响应(%s),它可能已经停了。' % type(exc).__name__)
        return 1
    print('已请求停止演示 IM。')
    return 0


def serve(runtime, port=DEFAULT_PORT, on_ready=None, on_exit=None):
    """运行演示 IM 直到 Ctrl+C 或 --stop。on_ready(lab) 返回 False 时立即停止。"""
    runtime.mkdir(parents=True, exist_ok=True)
    lock = acquire_lock(runtime)
    if lock is None:
        info = read_server_info(runtime)
        if info:
            print('演示 IM 已在运行:%s/' % info['url'])
        else:
            print('运行目录正被另一个实例使用:%s' % runtime)
        return 1
    lab = Lab(runtime)
    httpd = make_server(lab, port)
    write_json(runtime / 'server.json', {'url': lab.url, 'token': lab.token, 'pid': os.getpid()})
    worker = threading.Thread(target=httpd.serve_forever, kwargs={'poll_interval': 0.2}, daemon=True)
    worker.start()
    status = 0
    try:
        if on_ready is None or on_ready(lab) is not False:
            while worker.is_alive() and not lab.shutdown_requested.wait(0.3):
                pass
        else:
            status = 1
    except KeyboardInterrupt:
        print()
    finally:
        try:
            if on_exit:
                on_exit()
        finally:
            lab.stop()
            httpd.shutdown()
            httpd.server_close()
            lab.close()
            try:
                (runtime / 'server.json').unlink()
            except OSError:
                pass
            lock.close()
    return status


def main(argv=None):
    parser = argparse.ArgumentParser(description='本机 IM 通道实验室的演示 IM 服务')
    parser.add_argument('--port', type=int, default=DEFAULT_PORT, help='端口(默认 39123,被占用时换一个空闲端口;0 = 随机)')
    parser.add_argument('--runtime-dir', type=Path, default=default_runtime_dir(), help='运行目录(历史、server.json)')
    parser.add_argument('--stop', action='store_true', help='停止这个运行目录里正在运行的演示 IM')
    args = parser.parse_args(argv)
    runtime = args.runtime_dir.resolve()
    if args.stop:
        return request_stop(runtime)

    def ready(lab):
        print('演示 IM:  %s/' % lab.url, flush=True)
        print('运行目录: %s' % runtime, flush=True)
    return serve(runtime, args.port, ready)


if __name__ == '__main__':
    sys.exit(main())
