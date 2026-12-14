#!/usr/bin/env python3
"""本机 IM 通道实验室的自动测试(标准库 unittest)。

用真实的 server.py(临时运行目录、随机端口)和真实的 plugin/connector.py 子进程;
测试代码扮演 ACECode:像 daemon 那样设好插件环境变量,在连接程序的标准输入输出上
一行一个 JSON 收发。浏览器一侧直接调用演示 IM 的 HTTP 接口。

    python -m unittest discover -s scripts/channel_lab -p "test_*.py" -v

LabServer / FakeAce 也可以在别的脚本里复用(例如给浏览器页面喂各种卡片)。
"""
from __future__ import annotations

import json
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import uuid
from pathlib import Path
from urllib.error import HTTPError
from urllib.request import ProxyHandler, Request, build_opener

HERE = Path(__file__).resolve().parent
PLUGIN = HERE / 'plugin'
HTTP = build_opener(ProxyHandler({}))
ADDRESS = {'kind': 'private', 'chat': 'me', 'sender': 'me'}
# 1x1 的 PNG。
PNG = bytes.fromhex('89504e470d0a1a0a0000000d4948445200000001000000010806000000'
                    '1f15c4890000000d49444154789c6360f8cf00000301010018dd8db40000000049454e44ae426082')


def wait_for(check, timeout=10.0, interval=0.05):
    deadline = time.monotonic() + timeout
    while True:
        value = check()
        if value:
            return value
        if time.monotonic() > deadline:
            raise AssertionError('timed out waiting for condition')
        time.sleep(interval)


def child_env(extra=None):
    env = dict(os.environ)
    env['PYTHONDONTWRITEBYTECODE'] = '1'
    env['PYTHONIOENCODING'] = 'utf-8'
    env.update(extra or {})
    return env


class LabServer:
    """以子进程运行 server.py(随机端口,指定运行目录)。"""

    def __init__(self, runtime):
        self.runtime = Path(runtime).resolve()
        self.proc = subprocess.Popen(
            [sys.executable, str(HERE / 'server.py'), '--port', '0', '--runtime-dir', str(self.runtime)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=child_env())
        try:
            info = wait_for(self._info, 15)
        except BaseException:
            self.proc.kill()
            self.proc.wait(timeout=5)
            raise
        self.url, self.token = info['url'], info['token']

    def _info(self):
        if self.proc.poll() is not None:
            raise AssertionError('server.py exited early')
        try:
            info = json.loads((self.runtime / 'server.json').read_text(encoding='utf-8'))
            with HTTP.open(Request(info['url'] + '/api/health'), timeout=2) as response:
                response.read()
            return info
        except (OSError, ValueError, KeyError):
            return None

    def browser(self, path, data=None, origin=True):
        headers = {'Origin': self.url} if origin else {}
        body = None
        if data is not None:
            headers['Content-Type'] = 'application/json'
            body = json.dumps(data, ensure_ascii=False).encode('utf-8')
        request = Request(self.url + path, data=body, headers=headers, method='POST' if data is not None else 'GET')
        with HTTP.open(request, timeout=10) as response:
            return json.loads(response.read().decode('utf-8'))

    def send(self, text, card_action=None, label=None):
        data = {'text': text, 'client_id': uuid.uuid4().hex}
        if card_action:
            data['card_action'] = card_action
        if label:
            data['label'] = label
        return self.browser('/api/messages', data)

    def state(self):
        return self.browser('/api/state')

    def history(self):
        return self.browser('/api/history?limit=500')['messages']

    def stop(self):
        try:
            request = Request(self.url + '/admin/shutdown', data=b'{}', method='POST',
                              headers={'Content-Type': 'application/json', 'X-Lab-Token': self.token})
            with HTTP.open(request, timeout=5) as response:
                response.read()
            self.proc.wait(timeout=10)
        except (OSError, subprocess.TimeoutExpired):
            self.proc.kill()
            self.proc.wait(timeout=5)


class FakeAce:
    """像 ACECode 那样启动连接程序并在它的标准输入输出上说协议。"""

    def __init__(self, runtime, data_dir, plain=False, command=None, label='演示 IM'):
        env = child_env({
            'ACECODE_PLUGIN_NAME': 'channel-lab',
            'ACECODE_PLUGIN_ROOT': str(PLUGIN),
            'ACECODE_PLUGIN_DATA': str(data_dir),
            'ACECODE_PLUGIN_OPTION_DISPLAYNAME': label,
            'ACECODE_PLUGIN_OPTION_CARDDESCRIPTION': '',
            'ACECODE_PLUGIN_OPTION_PLAINTEXT': 'true' if plain else 'false',
            'ACECODE_PLUGIN_OPTION_RUNTIMEDIR': str(Path(runtime).resolve()),
        })
        argv = command or [sys.executable, str(PLUGIN / 'connector.py')]
        self.proc = subprocess.Popen(argv, cwd=str(PLUGIN), env=env, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.cv = threading.Condition()
        self.responses = {}
        self.events = []
        self.bad_lines = []
        self.next_id = 1
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for raw in iter(self.proc.stdout.readline, b''):
            try:
                frame = json.loads(raw.decode('utf-8'))
                if not isinstance(frame, dict):
                    raise ValueError('not an object')
            except ValueError:
                with self.cv:
                    self.bad_lines.append(raw)
                    self.cv.notify_all()
                continue
            with self.cv:
                if 'id' in frame:
                    self.responses[frame['id']] = frame
                else:
                    self.events.append(frame)
                self.cv.notify_all()

    def write(self, frame):
        self.proc.stdin.write((json.dumps(frame, ensure_ascii=False) + '\n').encode('utf-8'))
        self.proc.stdin.flush()

    def request(self, method, params=None, timeout=10):
        request_id = self.next_id
        self.next_id += 1
        self.write({'id': request_id, 'method': method, 'params': params or {}})
        with self.cv:
            if not self.cv.wait_for(lambda: request_id in self.responses, timeout):
                raise AssertionError('no response to %s' % method)
            return self.responses.pop(request_id)

    def notify(self, method, params):
        self.write({'method': method, 'params': params})

    def wait_event(self, check, timeout=10):
        """等一个满足 check 的事件,并把它从列表里取走。"""
        def find():
            for index, frame in enumerate(self.events):
                if check(frame):
                    return index
            return None
        with self.cv:
            index = None

            def ready():
                nonlocal index
                index = find()
                return index is not None
            if not self.cv.wait_for(ready, timeout):
                raise AssertionError('event not seen; got %r' % self.events[-5:])
            return self.events.pop(index)

    def wait_status(self, state, timeout=10):
        return self.wait_event(lambda f: f.get('event') == 'status' and f['params'].get('state') == state, timeout)

    def initialize(self, reason='user'):
        return self.request('initialize', {'protocol_version': 1, 'platform': 'channel-lab', 'reason': reason,
                                           'settings': {'watched_groups': []},
                                           'host_features': ['text_stream', 'cards', 'card_actions', 'commands',
                                                             'image_cards', 'split_question_cards']})

    def close(self):
        if self.proc.poll() is None:
            try:
                self.request('shutdown', {}, timeout=3)
            except (AssertionError, OSError):
                pass
            try:
                self.proc.stdin.close()
            except OSError:
                pass
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        self.reader.join(timeout=5)
        for stream in (self.proc.stdin, self.proc.stdout):
            try:
                stream.close()
            except OSError:
                pass


class TempDirs:
    def __init__(self):
        self.root = Path(tempfile.mkdtemp(prefix='channel-lab-test-'))

    def new(self, name):
        path = self.root / name
        path.mkdir(parents=True, exist_ok=True)
        return path

    def remove(self):
        shutil.rmtree(str(self.root), ignore_errors=True)


class ConnectorProtocolTest(unittest.TestCase):
    """一个演示 IM + 一个已连接的连接程序,扮演 ACECode 和浏览器把各种消息走一遍。"""

    @classmethod
    def setUpClass(cls):
        cls.dirs = TempDirs()
        cls.runtime = cls.dirs.new('runtime')
        cls.server = LabServer(cls.runtime)
        cls.ace = None
        try:
            cls.ace = FakeAce(cls.runtime, cls.dirs.new('plugin-data'))
            cls.init = cls.ace.initialize('user')
            cls.connected = cls.ace.wait_status('connected', 15)
            wait_for(lambda: cls.server.state()['connector']['online'])
        except BaseException:
            cls.tearDownClass()  # setUpClass 失败时 unittest 不调 tearDownClass,子进程得自己收
            raise

    @classmethod
    def tearDownClass(cls):
        if cls.ace is not None:
            cls.ace.close()
        cls.server.stop()
        cls.dirs.remove()

    def last_message(self):
        return self.server.history()[-1]

    def test_initialize_declares_rich_capabilities(self):
        # 场景:ACECode 发 initialize。期望:立即回复协议版本 1,并声明流式、全部卡片和命令表。
        self.assertTrue(self.init['ok'])
        result = self.init['result']
        self.assertEqual(1, result['protocol_version'])
        caps = result['capabilities']
        self.assertTrue(caps['text_stream'])
        self.assertEqual(300, caps['stream_interval_ms'])
        self.assertEqual({'notice', 'permission', 'question', 'question_single', 'question_multi',
                          'next_step', 'menu', 'list', 'choice', 'status', 'image'},
                         set(caps['cards']))
        self.assertTrue(caps['commands'])

    def test_status_connected_names_the_account(self):
        # 场景:连上演示 IM 之后。期望:status connected 带账号 me 和用户自己的名字,inbound 之前账号已知。
        params = self.connected['params']
        self.assertEqual('me', params['account'])
        self.assertEqual('我', params['display_name'])
        self.assertFalse(params['extra']['login_required'])
        self.assertEqual([], self.ace.bad_lines)

    def test_browser_message_arrives_as_inbound(self):
        # 场景:用户在浏览器里发一条消息。期望:连接程序报一条私聊 inbound,chat = sender = me。
        sent = self.server.send('你好,ACECode')
        frame = self.ace.wait_event(lambda f: f.get('event') == 'inbound' and f['params']['text'] == '你好,ACECode')
        params = frame['params']
        self.assertEqual(ADDRESS, params['address'])
        self.assertTrue(params['message_id'].startswith('lab-'))
        self.assertEqual({'message_id': sent['id']}, params['reply_context'])
        self.assertNotIn('card_action', params)

    def test_card_button_press_carries_card_action(self):
        # 场景:用户点卡片上的按钮。期望:inbound 的 text 是按钮的 command,并带 card_action。
        self.server.send('/approve 7', {'card_id': 'c_press', 'action_id': 'approve'}, label='允许')
        frame = self.ace.wait_event(lambda f: f.get('event') == 'inbound' and f['params']['text'] == '/approve 7')
        self.assertEqual({'card_id': 'c_press', 'action_id': 'approve'}, frame['params']['card_action'])

    def test_stream_deltas_and_final_become_one_message(self):
        # 场景:两段 stream_delta 之后,send_text 带同一个 stream_id 送来全文。
        # 期望:演示 IM 历史里只有一条最终消息,草稿被替换掉。
        stream = 's_' + uuid.uuid4().hex[:8]
        self.ace.notify('stream_delta', {'address': ADDRESS, 'stream_id': stream, 'seq': 1, 'offset': 0,
                                         'text': '你好', 'reply_context': {}})
        self.ace.notify('stream_delta', {'address': ADDRESS, 'stream_id': stream, 'seq': 2, 'offset': 2,
                                         'text': ',世界', 'reply_context': {}})
        drafts = wait_for(lambda: [d for d in self.server.state()['drafts'] if d['stream_id'] == stream
                                   and d['next_seq'] == 3])
        self.assertEqual('你好,世界', drafts[0]['text'])
        reply = self.ace.request('send_text', {'address': ADDRESS, 'text': '你好,世界!', 'reply_context': {},
                                               'stream_id': stream})
        self.assertEqual({'outcome': 'sent'}, reply['result'])
        finals = [m for m in self.server.history() if m.get('stream_id') == stream]
        self.assertEqual(1, len(finals))
        self.assertEqual('你好,世界!', finals[0]['text'])
        self.assertEqual([], [d for d in self.server.state()['drafts'] if d['stream_id'] == stream])

    def test_stream_gap_stops_appending(self):
        # 场景:seq 跳了一个(中间那条被丢了)。期望:草稿停在缺口之前,不把后面的片段接上去。
        stream = 's_' + uuid.uuid4().hex[:8]
        for seq, offset, text in ((1, 0, 'ab'), (3, 4, 'ef')):
            self.ace.notify('stream_delta', {'address': ADDRESS, 'stream_id': stream, 'seq': seq,
                                             'offset': offset, 'text': text, 'reply_context': {}})
        draft = wait_for(lambda: [d for d in self.server.state()['drafts']
                                  if d['stream_id'] == stream and d['stalled']])[0]
        self.assertEqual('ab', draft['text'])
        self.ace.request('send_text', {'address': ADDRESS, 'text': 'abcdef', 'reply_context': {}, 'stream_id': stream})
        self.assertEqual('abcdef', self.last_message()['text'])

    def test_stream_discard_removes_the_draft(self):
        # 场景:回复被判坏、要重新生成。期望:stream_discard 之后草稿消失,历史里没有这条回复。
        stream = 's_' + uuid.uuid4().hex[:8]
        self.ace.notify('stream_delta', {'address': ADDRESS, 'stream_id': stream, 'seq': 1, 'offset': 0,
                                         'text': '草稿', 'reply_context': {}})
        wait_for(lambda: any(d['stream_id'] == stream for d in self.server.state()['drafts']))
        self.ace.notify('stream_discard', {'address': ADDRESS, 'stream_id': stream, 'reason': 'corrupted'})
        wait_for(lambda: not any(d['stream_id'] == stream for d in self.server.state()['drafts']))
        self.assertFalse(any(m.get('stream_id') == stream for m in self.server.history()))

    def test_image_card_keeps_its_base64_picture(self):
        # 场景:ACECode 把回复里的图画成 PNG,以 image 卡片(base64)单独发来。
        # 期望:连接程序回 sent,历史里这条消息就是那张卡片,图片数据原样保存,页面能直接显示。
        import base64
        card = {'acecode': 'card/1', 'type': 'image', 'id': 'c_' + uuid.uuid4().hex[:12], 'kind': 'visual',
                'data': base64.b64encode(PNG).decode('ascii'), 'mime_type': 'image/png', 'width': 1, 'height': 1,
                'bytes': len(PNG), 'index': 1, 'fallback_text': '[可视化图表] 请在 ACECode 桌面版或网页中查看'}
        reply = self.ace.request('send_card', {'address': ADDRESS, 'card': card, 'reply_context': {}})
        self.assertEqual({'outcome': 'sent'}, reply['result'])
        message = self.last_message()
        self.assertEqual(('card', 'image'), (message['kind'], message['card']['type']))
        self.assertEqual(card['data'], message['card']['data'])

    def test_card_and_update_are_persisted(self):
        # 场景:权限卡片送达后被回答。期望:历史里保留卡片,并记下 closed 状态和说明文字。
        card = {'acecode': 'card/1', 'type': 'permission', 'id': 'c_' + uuid.uuid4().hex[:12],
                'title': '需要你确认一个操作:bash', 'body': '{"command":"ls"}', 'request_id': '7', 'tool': 'bash',
                'actions': [{'id': 'approve', 'label': '允许', 'style': 'primary', 'command': '/approve 7'},
                            {'id': 'deny', 'label': '拒绝', 'style': 'danger', 'command': '/deny 7'}],
                'fallback_text': '需要你确认一个操作:bash'}
        reply = self.ace.request('send_card', {'address': ADDRESS, 'card': card, 'reply_context': {}})
        self.assertEqual({'outcome': 'sent'}, reply['result'])
        message = self.last_message()
        self.assertEqual(('card', card['id']), (message['kind'], message['card']['id']))
        reply = self.ace.request('update_card', {'address': ADDRESS, 'card_id': card['id'], 'type': 'permission',
                                                 'state': 'closed', 'text': '已允许'})
        self.assertEqual({'outcome': 'sent'}, reply['result'])
        message = [m for m in self.server.history() if m['id'] == message['id']][0]
        self.assertEqual(('closed', '已允许'), (message['state'], message['state_text']))
        # 不认识的卡片也要回复,而且算送到。
        reply = self.ace.request('update_card', {'address': ADDRESS, 'card_id': 'c_missing', 'type': 'notice',
                                                 'state': 'expired', 'text': ''})
        self.assertEqual({'outcome': 'sent'}, reply['result'])

    def test_set_commands_reaches_the_browser(self):
        # 场景:ACECode 初始化后发命令表。期望:浏览器从演示 IM 拿得到,用于输入 / 时补全。
        commands = [{'name': '/status', 'short': '/st', 'args': '', 'description': '查看状态', 'group': '会话',
                     'command': '/status'},
                    {'name': '/model', 'short': '', 'args': '<名字>', 'description': '切换模型', 'group': '会话',
                     'fill': '/model '}]
        self.ace.notify('set_commands', {'commands': commands})
        wait_for(lambda: self.server.state()['commands'] == commands)

    def test_send_file_stores_the_image(self):
        # 场景:模型展示一张图片(send_file 带本地路径)。期望:演示 IM 存下文件,浏览器能按图片取到。
        path = self.dirs.new('files') / 'dot.png'
        path.write_bytes(PNG)
        reply = self.ace.request('send_file', {'address': ADDRESS, 'path': str(path), 'name': 'dot.png',
                                               'mime_type': 'image/png', 'reply_context': {}})
        self.assertEqual({'outcome': 'sent'}, reply['result'])
        message = self.last_message()
        self.assertEqual('file', message['kind'])
        self.assertTrue(message['file']['image'])
        with HTTP.open(Request(self.server.url + message['file']['url']), timeout=5) as response:
            self.assertEqual('image/png', response.headers['Content-Type'])
            self.assertEqual(PNG, response.read())

    def test_unknown_request_fails_and_unknown_notification_is_ignored(self):
        # 场景:ACECode 比连接程序新,发来没见过的请求和通知。期望:请求回错误,通知不理,进程照常工作。
        self.ace.notify('brand_new_notification', {'x': 1})
        reply = self.ace.request('brand_new_method', {})
        self.assertFalse(reply['ok'])
        self.assertIn('error', reply)
        self.assertEqual({'ok': False, 'error': '演示 IM 不提供附件下载'},
                         self.ace.request('download', {'attachment': {}, 'dest': 'x'})['result'])
        self.assertEqual({}, self.ace.request('configure', {'settings': {'watched_groups': []}})['result'])
        self.assertTrue(self.ace.request('action', {'name': 'login', 'args': {}})['ok'])

    def test_browser_event_stream_pushes_snapshot_then_deltas(self):
        # 场景:浏览器打开页面。期望:SSE 先给一份快照,之后的草稿片段实时推过来。
        request = Request(self.server.url + '/api/events', headers={'Accept': 'text/event-stream'})
        events = []
        with HTTP.open(request, timeout=10) as response:
            def read_event():
                name, data = None, None
                while True:
                    line = response.readline().decode('utf-8').rstrip('\r\n')
                    if line.startswith('event:'):
                        name = line[6:].strip()
                    elif line.startswith('data:'):
                        data = json.loads(line[5:])
                    elif not line and name:
                        return name, data
            events.append(read_event())
            stream = 's_' + uuid.uuid4().hex[:8]
            self.ace.notify('stream_delta', {'address': ADDRESS, 'stream_id': stream, 'seq': 1, 'offset': 0,
                                             'text': '实时', 'reply_context': {}})
            while events[-1][0] != 'delta':
                events.append(read_event())
        self.assertEqual('snapshot', events[0][0])
        self.assertTrue(events[0][1]['connector']['online'])
        self.assertEqual({'stream_id': stream, 'seq': 1, 'offset': 0, 'text': '实时'}, events[-1][1])
        self.ace.notify('stream_discard', {'address': ADDRESS, 'stream_id': stream, 'reason': 'ended'})

    def test_browser_endpoints_reject_other_sites_and_connector_needs_token(self):
        # 场景:别的网站或没有口令的程序来调接口。期望:一律 403。
        with self.assertRaises(HTTPError) as ctx:
            request = Request(self.server.url + '/api/state', headers={'Origin': 'http://evil.example'})
            HTTP.open(request, timeout=5)
        self.assertEqual(403, ctx.exception.code)
        with self.assertRaises(HTTPError) as ctx:
            request = Request(self.server.url + '/connector/frames', data=b'{"type":"typing"}', method='POST',
                              headers={'Content-Type': 'application/json', 'X-Lab-Token': 'wrong'})
            HTTP.open(request, timeout=5)
        self.assertEqual(403, ctx.exception.code)


class RuntimeUpgradeTest(unittest.TestCase):
    def test_old_lab_history_in_the_runtime_dir_does_not_break_startup(self):
        # 场景:默认运行目录里还留着旧版实验室(走已删除的 /rc 协议)的 history.sqlite3,表结构不同。
        # 期望:新的演示 IM 照常启动,旧文件原样不动。
        # 回归:新服务曾直接打开同名库,建索引时报 no such column: card_id 退出。
        import sqlite3
        runtime = Path(tempfile.mkdtemp(prefix='lab-upgrade-'))
        try:
            old = sqlite3.connect(str(runtime / 'history.sqlite3'))
            old.execute('CREATE TABLE messages (id INTEGER PRIMARY KEY, room TEXT, text TEXT)')
            old.commit()
            old.close()
            server = LabServer(runtime)
            try:
                self.assertTrue(server.url.startswith('http://127.0.0.1:'))
            finally:
                server.stop()
            self.assertTrue((runtime / 'history.sqlite3').exists())
        finally:
            shutil.rmtree(runtime, ignore_errors=True)


class ProfileTest(unittest.TestCase):
    def test_profile_takes_models_and_the_lab_options_only(self):
        # 场景:隔离的 ACECode 配置从用户真实配置里复制模型;启动时给了 --web-dir 与 --image-limit-kb,
        # 第二次启动不再给。
        # 期望:第一次写入网页目录与图片上限;第二次两项都去掉(不沿用上次的实验设置),模型照样复制,
        # 真实配置里的其它段(例如 web.static_dir)不进隔离配置。
        sys.path.insert(0, str(HERE))
        import lab
        root = Path(tempfile.mkdtemp(prefix='lab-profile-'))
        real = root / 'real'
        real.mkdir()
        (real / 'config.json').write_text(json.dumps({
            'saved_models': [{'name': 'm'}], 'default_model_name': 'm',
            'web': {'static_dir': 'X:/old/dist'}, 'channel_images': {'max_base64_bytes': 1}}), encoding='utf-8')
        original = lab.real_data_dir
        lab.real_data_dir = lambda: real
        try:
            runtime = root / 'runtime'
            lab.prepare_profile(runtime, root / 'dist', 20)
            target = runtime / 'profile' / '.acecode' / 'config.json'
            config = json.loads(target.read_text(encoding='utf-8'))
            self.assertEqual([{'name': 'm'}], config['saved_models'])
            self.assertEqual(str((root / 'dist').resolve()), config['web']['static_dir'])
            self.assertEqual(20 * 1024, config['channel_images']['max_base64_bytes'])
            lab.prepare_profile(runtime)
            config = json.loads(target.read_text(encoding='utf-8'))
            self.assertNotIn('static_dir', config.get('web', {}))
            self.assertNotIn('channel_images', config)
            self.assertEqual('m', config['default_model_name'])
        finally:
            lab.real_data_dir = original
            shutil.rmtree(root, ignore_errors=True)


class ConnectorLifecycleTest(unittest.TestCase):
    def setUp(self):
        self.dirs = TempDirs()
        self.servers = []
        self.aces = []

    def tearDown(self):
        for ace in self.aces:
            ace.close()
        for server in self.servers:
            server.stop()
        self.dirs.remove()

    def start(self, runtime, **kwargs):
        ace = FakeAce(runtime, self.dirs.new('data-%d' % len(self.aces)), **kwargs)
        self.aces.append(ace)
        return ace

    def test_plain_text_mode_declares_nothing_rich_and_waits_for_the_server(self):
        # 场景:选项 plainText 为 true,演示 IM 还没运行。
        # 期望:不声明流式 / 卡片 / 命令(看到的是纯文本兜底),状态是 retrying 并说明原因。
        ace = self.start(self.dirs.new('nothing-here'), plain=True)
        caps = ace.initialize()['result']['capabilities']
        for key in ('text_stream', 'stream_interval_ms', 'cards', 'commands'):
            self.assertNotIn(key, caps)
        ace.wait_status('connecting')
        detail = ace.wait_status('retrying')['params']['detail']
        self.assertIn('没有运行', detail)

    def test_browser_send_is_refused_while_acecode_is_offline(self):
        # 场景:没有连接程序连着演示 IM 时用户发消息。期望:409,消息不进历史,不会攒着以后补发。
        server = LabServer(self.dirs.new('runtime'))
        self.servers.append(server)
        with self.assertRaises(HTTPError) as ctx:
            server.send('有人吗')
        self.assertEqual(409, ctx.exception.code)
        self.assertEqual([], server.history())

    def test_shutdown_exits_cleanly(self):
        # 场景:用户关掉通道卡片。期望:shutdown 回 {},进程在 3 秒内以 0 退出。
        server = LabServer(self.dirs.new('runtime'))
        self.servers.append(server)
        ace = self.start(server.runtime)
        ace.initialize()
        ace.wait_status('connected')
        reply = ace.request("shutdown")
        self.assertEqual((True, {}), (reply["ok"], reply["result"]))
        self.assertEqual(0, ace.proc.wait(timeout=3))
        # 道别之后演示 IM 立刻显示离线。
        wait_for(lambda: not server.state()['connector']['online'], 2)

    def test_stdin_eof_exits(self):
        # 场景:daemon 崩溃,标准输入被关。期望:连接程序自己退出,不留孤儿进程。
        ace = self.start(self.dirs.new('runtime'))
        ace.initialize('auto')
        ace.proc.stdin.close()
        self.assertEqual(0, ace.proc.wait(timeout=5))

    def test_auto_start_does_not_take_the_im_back(self):
        # 场景:另一个连接程序已连着演示 IM,daemon 自动重启时(reason auto)又启动一个。
        # 期望:新的不抢,报需要登录;用户点「登录」(action login)后才接管,旧的那个随之要求重新登录。
        server = LabServer(self.dirs.new('runtime'))
        self.servers.append(server)
        first = self.start(server.runtime)
        first.initialize('user')
        first.wait_status('connected')
        second = self.start(server.runtime)
        second.initialize('auto')
        failed = second.wait_status('failed', 15)['params']
        self.assertTrue(failed['extra']['login_required'])
        second.request('action', {'name': 'login', 'args': {}})
        second.wait_status('connected')
        self.assertTrue(first.wait_status('failed')['params']['extra']['login_required'])

    @unittest.skipUnless(os.name == 'nt', 'Windows launcher')
    def test_windows_cmd_launcher_keeps_stdout_clean(self):
        # 场景:ACECode 在 Windows 上用 cmd.exe /d /s /c 启动 bin\connector.cmd。
        # 期望:批处理不往标准输出写任何东西,一直等到 Python 退出。
        script = str(PLUGIN / 'bin' / 'connector.cmd')
        ace = self.start(self.dirs.new('runtime'), command='cmd.exe /d /s /c "%s"' % subprocess.list2cmdline([script]))
        self.assertTrue(ace.initialize('auto')['ok'])
        self.assertEqual({}, ace.request('shutdown')['result'])
        self.assertEqual(0, ace.proc.wait(timeout=5))
        self.assertEqual([], ace.bad_lines)

    @unittest.skipIf(os.name == 'nt', 'POSIX launcher')
    def test_posix_launcher(self):
        ace = self.start(self.dirs.new('runtime'), command=['sh', str(PLUGIN / 'bin' / 'connector')])
        self.assertTrue(ace.initialize('auto')['ok'])
        self.assertEqual({}, ace.request('shutdown')['result'])
        self.assertEqual(0, ace.proc.wait(timeout=5))


if __name__ == '__main__':
    unittest.main()
