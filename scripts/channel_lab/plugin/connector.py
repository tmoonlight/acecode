#!/usr/bin/env python3
"""演示 IM 的连接程序:一个 ACECode 消息通道插件(acecode.channel-platform.v1)。

ACECode 把它当常驻子进程启动,标准输入输出上每行一个 JSON(协议见
docs/channel-platform-plugin.md)。它把 ACECode 发来的消息、草稿、卡片和文件转给本机的
演示 IM 服务(scripts/channel_lab/server.py),再把浏览器里打的字作为 inbound 交回 ACECode。

只用 Python 标准库,Python 3.8 及以上。几条规矩:
- 标准输出只写协议行(UTF-8,每行写完立即 flush);其它输出一律不进标准输出。
- 标准错误会被 ACECode 丢掉,日志写到 ACECODE_PLUGIN_DATA/connector.log。
- initialize 立刻回复,连接演示 IM 这类慢事放到回复之后,进度用 status 事件报告。
- ACECode 自己发出的消息绝不当成 inbound 报回去:只有浏览器里用户发的消息才会进 inbound。

另外演示插件设置页按钮(docs/plugins.md「设置页按钮」):
- action「open」把演示 IM 的地址交回去,ACECode 在浏览器里打开;
- 连上演示 IM 后经 set_options 回填 accountName(清单 liveOptions 里列了它,回填不会重启本程序);
- 用 --check 启动时是「检查演示 IM」按钮的一次性程序:读一行 JSON,逐行输出事件后退出。
"""
from __future__ import annotations

import json
import os
import sys
import tempfile
import threading
import time
import traceback
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import ProxyHandler, Request, build_opener

PROTOCOL_VERSION = 1
ACCOUNT = 'me'            # 自己给自己发消息:账号、私聊的 chat 与 sender 都是它
SELF_NAME = '我'
DEFAULT_LABEL = '演示 IM'
MAX_LINE_BYTES = 1024 * 1024
MAX_UPLOAD_BYTES = 25 * 1024 * 1024
MAX_LOG_BYTES = 1024 * 1024
RETRY_SECONDS = 2.0
STREAM_TIMEOUT = 40       # 服务每 15 秒发一次心跳,超过这么久没动静就重连
CARD_TYPES = ['notice', 'permission', 'question', 'question_single', 'question_multi',
              'next_step', 'menu', 'list', 'choice', 'status', 'image']

# 本机地址也别走系统代理。
HTTP = build_opener(ProxyHandler({}))


def env_key(key):
    """与 ACECode 的 plugin_catalog.cpp env_key 相同:字母数字转大写,其余变成下划线。"""
    return ''.join(c.upper() if c.isascii() and c.isalnum() else '_' for c in key)


def option(key, default=''):
    value = os.environ.get('ACECODE_PLUGIN_OPTION_' + env_key(key))
    return default if value is None else value


def option_flag(key):
    return option(key).strip().lower() in ('1', 'true', 'yes', 'on')


def default_runtime_dir():
    return Path(tempfile.gettempdir()) / 'acecode-channel-lab'


def spaced(label):
    """中文里夹英文名时两边留空格:「演示 IM 没有运行」,而不是「演示 IM没有运行」。"""
    head = ' ' if label[:1].isascii() and label[:1].isalnum() else ''
    tail = ' ' if label[-1:].isascii() and label[-1:].isalnum() else ''
    return head, label, tail


class Log:
    """追加写日志文件;超过 1 MiB 时换到 .1。写不了就算了,不能影响协议。"""

    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()

    def __call__(self, text):
        line = time.strftime('%Y-%m-%d %H:%M:%S') + ' ' + text + '\n'
        with self.lock:
            try:
                self.path.parent.mkdir(parents=True, exist_ok=True)
                if self.path.exists() and self.path.stat().st_size > MAX_LOG_BYTES:
                    os.replace(str(self.path), str(self.path) + '.1')
                with self.path.open('a', encoding='utf-8') as handle:
                    handle.write(line)
            except OSError:
                pass


class Output:
    """协议输出:一行一个 JSON,UTF-8,写完立即 flush;两个线程共用,所以加锁。"""

    def __init__(self, stream):
        self.stream = stream
        self.lock = threading.Lock()

    def send(self, frame):
        data = (json.dumps(frame, ensure_ascii=False, separators=(',', ':')) + '\n').encode('utf-8', 'replace')
        with self.lock:
            try:
                self.stream.write(data)
                self.stream.flush()
            except (OSError, ValueError):
                pass  # ACECode 已经关了管道,马上就会读到 EOF 退出

    def event(self, name, params):
        self.send({'event': name, 'params': params})


class RequestError(Exception):
    """回给 ACECode 的 {"ok": false, "error": ...}。"""


class ServerError(Exception):
    """演示 IM 服务连不上(reachable 为假)或拒绝了请求。"""

    def __init__(self, message, reachable=False):
        super().__init__(message)
        self.reachable = reachable


class ImServer:
    """经运行目录里的 server.json 找到演示 IM 服务(地址 + 连接程序口令)。"""

    def __init__(self, runtime):
        self.runtime = runtime
        self.lock = threading.Lock()
        self.url = ''
        self.token = ''

    def load(self):
        try:
            info = json.loads((self.runtime / 'server.json').read_text(encoding='utf-8'))
            url, token = info['url'], info['token']
            if not (isinstance(url, str) and url.startswith('http://127.0.0.1:') and isinstance(token, str)):
                raise ValueError('bad server.json')
        except (OSError, ValueError, KeyError, TypeError):
            with self.lock:
                self.url, self.token = '', ''
            return False
        with self.lock:
            self.url, self.token = url.rstrip('/'), token
        return True

    def endpoint(self):
        with self.lock:
            return self.url, self.token

    def call(self, path, payload=None, body=None, content_type='application/json', timeout=10):
        """POST 给演示 IM;连不上时重读一次 server.json(服务可能换了端口)再试一次。"""
        if payload is not None:
            body = json.dumps(payload, ensure_ascii=False).encode('utf-8')
        last = '演示 IM 没有运行'
        for attempt in range(2):
            url, token = self.endpoint()
            if not url or attempt:
                if not self.load():
                    break
                url, token = self.endpoint()
            request = Request(url + path, data=body, method='POST',
                              headers={'Content-Type': content_type, 'X-Lab-Token': token})
            try:
                with HTTP.open(request, timeout=timeout) as response:
                    return json.loads(response.read().decode('utf-8') or '{}')
            except HTTPError as exc:
                try:
                    detail = json.loads(exc.read().decode('utf-8')).get('error', '')
                except (ValueError, AttributeError, OSError):
                    detail = ''
                if exc.code == 403 and not attempt:
                    continue  # 口令过期:服务重启过,重读 server.json
                raise ServerError(detail or '演示 IM 拒绝了请求(HTTP %d)' % exc.code, reachable=True)
            except (OSError, URLError, ValueError) as exc:
                last = '演示 IM 没有响应(%s)' % type(exc).__name__
        raise ServerError(last)


class Connector:
    def __init__(self, output, log):
        self.out = output
        self.log = log
        self.label = option('displayName').strip() or DEFAULT_LABEL
        self.plain = option_flag('plainText')
        runtime = option('runtimeDir').strip()
        self.server = ImServer(Path(runtime) if runtime else default_runtime_dir())
        self.settings = {}
        self.commands = None          # 最近一次 set_commands,演示 IM 重启后补发
        self.stop = threading.Event()
        self.wake = threading.Event()
        self.takeover = False         # initialize 的 reason 为 user,或用户点了「登录」才抢回连接
        self.link = None
        self.status_lock = threading.Lock()
        self.last_status = None
        self.response = None          # 正在读的事件流,退出时关掉
        self.connection = None        # 演示 IM 给这条事件流的编号,退出时凭它说再见
        self.host_features = []       # initialize 里 ACECode 声明的能力
        self.account_name = option('accountName').strip()  # liveOptions:configure 的 options 会更新它

    # ---- 状态 ----

    def status(self, state, detail='', login_required=False, force=False):
        key = (state, detail, login_required)
        with self.status_lock:
            if key == self.last_status and not force:
                return
            self.last_status = key
        self.out.event('status', {
            'state': state, 'detail': detail, 'retry_stopped': login_required,
            'account': ACCOUNT, 'display_name': SELF_NAME,
            'extra': {'login_required': login_required},
        })
        self.log('status %s %s' % (state, detail))

    # ---- ACECode -> 连接程序 ----

    def capabilities(self):
        caps = {'max_text_units': 65536, 'supports_typing': True, 'max_upload_bytes': MAX_UPLOAD_BYTES}
        if not self.plain:
            caps.update({'text_stream': True, 'stream_interval_ms': 300,
                         'cards': list(CARD_TYPES), 'commands': True})
        return caps

    def forward(self, frame):
        """转给演示 IM;返回 send_text 一类请求的结果。"""
        try:
            self.server.call('/connector/frames', frame)
            return {'outcome': 'sent'}
        except ServerError as exc:
            return {'outcome': 'failed', 'error': str(exc)}

    def handle_request(self, method, params):
        if method == 'initialize':
            self.settings = params.get('settings') if isinstance(params.get('settings'), dict) else {}
            self.takeover = params.get('reason') == 'user'
            features = params.get('host_features')
            self.host_features = features if isinstance(features, list) else []
            return {'protocol_version': PROTOCOL_VERSION, 'capabilities': self.capabilities()}
        if method == 'configure':
            self.settings = params.get('settings') if isinstance(params.get('settings'), dict) else {}
            options = params.get('options')
            if isinstance(options, dict) and isinstance(options.get('accountName'), str):
                self.account_name = options['accountName']  # 用户在设置页改了,或者是自己刚回填的
                self.log('accountName is now %s' % self.account_name)
            return {}
        if method == 'send_text':
            text = params.get('text')
            if not isinstance(text, str):
                raise RequestError('text must be a string')
            frame = {'type': 'text', 'text': text, 'reply_to': reply_to(params)}
            stream_id = params.get('stream_id')
            if isinstance(stream_id, str) and stream_id:
                frame['stream_id'] = stream_id
            return self.forward(frame)
        if method == 'send_card':
            card = params.get('card')
            if not isinstance(card, dict):
                raise RequestError('card must be an object')
            return self.forward({'type': 'card', 'card': card, 'reply_to': reply_to(params)})
        if method == 'update_card':
            frame = {'type': 'card_update', 'card_id': params.get('card_id'), 'card_type': params.get('type'),
                     'state': params.get('state'), 'text': params.get('text')}
            try:
                self.server.call('/connector/frames', frame)
            except ServerError as exc:
                # 演示 IM 不认识这张卡片(例如历史被清空)也算送到:ACECode 拿这个失败做不了什么。
                if not exc.reachable:
                    return {'outcome': 'failed', 'error': str(exc)}
            return {'outcome': 'sent'}
        if method == 'send_file':
            return self.send_file(params)
        if method == 'download':
            return {'ok': False, 'error': '演示 IM 不提供附件下载'}
        if method == 'action':
            name = params.get('name')
            if name == 'login':
                # 用户在卡片或设置页上点了「登录」:允许抢回连接,马上重试;结果经 status 报告。
                self.takeover = True
                self.wake.set()
                return {'ok': True, 'message': '正在重新连接%s%s%s' % spaced(self.label)}
            if name == 'open':
                # 设置页的「打开演示 IM」:把地址交回去,由 ACECode 在用户的浏览器里打开。
                if not self.server.load():
                    return {'ok': False, 'message': '%s%s没有运行,请先运行 lab.py' % spaced(self.label)[1:]}
                return {'ok': True, 'open_url': self.server.endpoint()[0] + '/'}
            raise RequestError('不支持的操作:%s' % name)
        if method == 'shutdown':
            return {}
        raise RequestError('unknown method: %s' % method)

    def send_file(self, params):
        path = params.get('path')
        if not isinstance(path, str) or not path:
            raise RequestError('path must be a string')
        name = params.get('name') if isinstance(params.get('name'), str) and params.get('name') else Path(path).name
        mime = params.get('mime_type') if isinstance(params.get('mime_type'), str) else ''
        try:
            size = os.path.getsize(path)
            if size > MAX_UPLOAD_BYTES:
                return {'outcome': 'failed', 'error': '文件超过 25 MiB'}
            with open(path, 'rb') as handle:
                data = handle.read()
        except OSError as exc:
            return {'outcome': 'failed', 'error': '读不到文件(%s)' % type(exc).__name__}
        query = urlencode({'name': name, 'mime': mime, 'reply_to': reply_to(params) or ''})
        try:
            self.server.call('/connector/files?' + query, body=data,
                             content_type='application/octet-stream', timeout=60)
            return {'outcome': 'sent'}
        except ServerError as exc:
            return {'outcome': 'failed', 'error': str(exc)}

    def handle_notification(self, method, params):
        if method == 'stream_delta':
            frame = {'type': 'delta'}
            for key in ('stream_id', 'seq', 'offset', 'text'):
                frame[key] = params.get(key)
            self.notify(frame)
        elif method == 'stream_discard':
            self.notify({'type': 'discard', 'stream_id': params.get('stream_id'), 'reason': params.get('reason')})
        elif method == 'set_commands':
            commands = params.get('commands')
            if isinstance(commands, list):
                self.commands = commands
                self.notify({'type': 'commands', 'commands': commands})
        elif method == 'set_typing':
            self.notify({'type': 'typing', 'on': bool(params.get('on'))})
        # 其它通知忽略:ACECode 可能先于连接程序扩展协议。

    def backfill_account(self):
        """连上之后把账号名交还给 ACECode(登录后回填的演示)。值没变就不发:ACECode 也会忽略。"""
        name = '%s@%s' % (SELF_NAME, self.label)
        if 'plugin_options' not in self.host_features or self.account_name == name:
            return
        self.account_name = name
        self.out.event('set_options', {'options': {'accountName': name}})

    def notify(self, frame):
        try:
            self.server.call('/connector/frames', frame, timeout=5)
        except ServerError as exc:
            self.log('dropped %s: %s' % (frame.get('type'), exc))

    # ---- 演示 IM -> ACECode ----

    def start_link(self):
        if self.link is None:
            self.status('connecting', '正在连接%s%s' % spaced(self.label)[:2])
            self.link = threading.Thread(target=self.link_loop, name='im-link', daemon=True)
            self.link.start()

    def link_loop(self):
        busy = 0
        while not self.stop.is_set():
            outcome = self.link_once()
            if self.stop.is_set():
                break
            busy = busy + 1 if outcome == 'busy' else 0
            if outcome == 'replaced' or busy >= 3:
                # 另一个连接程序在用演示 IM(或刚把它接管了):不自己抢,等用户点「登录」。
                # 前两次 busy 先等等:ACECode 重启连接程序时,上一个进程的连接可能还没断干净。
                busy = 0
                self.status('failed', '另一个连接程序正在使用%s%s' % spaced(self.label)[:2], login_required=True)
                self.wake.wait()
            else:
                self.wake.wait(1.0 if outcome == 'busy' else RETRY_SECONDS)
            self.wake.clear()

    def link_once(self):
        if not self.server.load():
            self.status('retrying', '%s%s没有运行,请先运行 lab.py' % spaced(self.label)[1:])
            return 'retry'
        url, token = self.server.endpoint()
        query = urlencode({'takeover': '1' if self.takeover else '0'})
        request = Request(url + '/connector/events?' + query,
                          headers={'X-Lab-Token': token, 'Accept': 'text/event-stream'})
        try:
            response = HTTP.open(request, timeout=STREAM_TIMEOUT)
        except HTTPError as exc:
            if exc.code == 409:
                return 'busy'
            self.status('retrying', '%s%s拒绝连接(HTTP %d)' % (spaced(self.label)[1:] + (exc.code,)))
            return 'retry'
        except (OSError, URLError, ValueError):
            self.status('retrying', '%s%s没有运行,请先运行 lab.py' % spaced(self.label)[1:])
            return 'retry'
        self.response = response
        try:
            self.takeover = False
            hello = {'type': 'hello', 'name': self.label, 'plain': self.plain}
            if self.commands is not None and not self.plain:
                hello['commands'] = self.commands
            self.notify(hello)
            self.status('connected')
            self.backfill_account()
            return self.read_stream(response)
        except (OSError, ValueError) as exc:
            self.log('stream closed: %s' % type(exc).__name__)
            if not self.stop.is_set():
                self.status('retrying', '与%s%s%s的连接断开,正在重连' % spaced(self.label))
            return 'retry'
        finally:
            self.response = None
            self.connection = None
            try:
                response.close()
            except OSError:
                pass

    def read_stream(self, response):
        """读 Server-Sent Events:event 行定类型,data 行是 JSON,空行结束一条。"""
        event, data = 'message', []
        while not self.stop.is_set():
            raw = response.readline()
            if not raw:
                raise OSError('stream ended')
            line = raw.decode('utf-8', 'replace').rstrip('\r\n')
            if not line:
                if data:
                    payload = json.loads('\n'.join(data))
                    if event == 'replaced':
                        return 'replaced'
                    if event == 'ready' and isinstance(payload, dict):
                        self.connection = payload.get('connection')
                    elif event == 'message':
                        self.inbound(payload)
                event, data = 'message', []
            elif line.startswith(':'):
                continue  # 心跳
            elif line.startswith('event:'):
                event = line[6:].strip()
            elif line.startswith('data:'):
                data.append(line[5:].lstrip(' '))
        return 'retry'

    def inbound(self, message):
        if not isinstance(message, dict) or not isinstance(message.get('text'), str):
            return
        params = {
            'address': {'kind': 'private', 'chat': ACCOUNT, 'sender': ACCOUNT},
            'message_id': 'lab-%s-%s' % (message.get('instance', 'x'), message.get('id')),
            'text': message['text'],
            'mentioned': False,
            'from_self': False,
            'sender_name': SELF_NAME,
            'chat_name': '',
            'timestamp_ms': int(message.get('created_ms') or time.time() * 1000),
            'quote_text': '',
            'attachments': [],
            'reply_context': {'message_id': message.get('id')},
        }
        action = message.get('action')   # 浏览器里点的是卡片按钮
        if isinstance(action, dict) and isinstance(action.get('card_id'), str):
            params['card_action'] = {'card_id': action['card_id'], 'action_id': str(action.get('action_id') or '')}
        self.out.event('inbound', params)
        self.log('inbound %s%s' % (params['message_id'], ' (card action)' if 'card_action' in params else ''))

    def close(self):
        self.stop.set()
        self.wake.set()
        if self.connection is not None and self.response is not None:
            # 先告诉演示 IM 这条连接结束了:ACECode 紧接着启动的新进程不会被当成「另一个连接程序」。
            try:
                self.server.call('/connector/frames', {'type': 'bye', 'connection': self.connection}, timeout=1)
            except ServerError:
                pass
        response = self.response
        if response is not None:
            try:
                response.close()
            except OSError:
                pass


def reply_to(params):
    context = params.get('reply_context')
    if isinstance(context, dict) and isinstance(context.get('message_id'), int):
        return context['message_id']
    return None


def read_frames(stream, log):
    """逐行读 ACECode 的帧;超过 1 MiB 的行整行丢掉。读到 EOF 结束。"""
    while True:
        line = stream.readline(MAX_LINE_BYTES + 1)
        if not line:
            return
        if len(line) > MAX_LINE_BYTES and not line.endswith(b'\n'):
            while line and not line.endswith(b'\n'):
                line = stream.readline(MAX_LINE_BYTES + 1)
            log('dropped an oversized line')
            continue
        text = line.decode('utf-8', 'replace').strip()
        if not text:
            continue
        try:
            frame = json.loads(text)
        except ValueError:
            log('dropped a line that is not JSON')
            continue
        if isinstance(frame, dict):
            yield frame


def run_check():
    """「检查演示 IM」按钮(settingsActions 的 command 动作):一次性运行,标准输出逐行写事件。"""
    out = Output(sys.stdout.buffer)
    sys.stdout = sys.stderr
    try:
        request = json.loads(sys.stdin.readline() or '{}')
    except ValueError:
        request = {}
    label = option('displayName').strip() or DEFAULT_LABEL
    runtime = option('runtimeDir').strip()
    server = ImServer(Path(runtime) if runtime else default_runtime_dir())
    out.send({'event': 'notify', 'text': '正在检查%s%s%s' % spaced(label), 'level': 'info'})
    if not server.load():
        out.send({'event': 'result', 'ok': False, 'message': '%s%s没有运行,请先运行 lab.py' % spaced(label)[1:]})
        return 0
    url = server.endpoint()[0]
    try:
        with HTTP.open(Request(url + '/', method='GET'), timeout=5) as response:
            response.read(1)
    except (OSError, URLError, ValueError, HTTPError):
        out.send({'event': 'result', 'ok': False, 'message': '%s%s没有响应' % spaced(label)[1:]})
        return 0
    out.send({'event': 'result', 'ok': True, 'message': '%s%s在 %s 运行' % (spaced(label)[1:] + (url,)),
              'data': {'url': url, 'action': request.get('action')}})
    return 0


def main():
    if '--check' in sys.argv[1:]:
        return run_check()
    output = Output(sys.stdout.buffer)
    # 标准输出只留给协议:误打的 print 改去标准错误(ACECode 会丢掉)。
    sys.stdout = sys.stderr
    data_dir = os.environ.get('ACECODE_PLUGIN_DATA') or option('runtimeDir').strip() or str(default_runtime_dir())
    log = Log(Path(data_dir) / 'connector.log')
    connector = Connector(output, log)
    log('started, plain=%s, python %s' % (connector.plain, sys.version.split()[0]))
    try:
        for frame in read_frames(sys.stdin.buffer, log):
            method = frame.get('method')
            params = frame.get('params') if isinstance(frame.get('params'), dict) else {}
            if 'id' not in frame:
                try:
                    connector.handle_notification(method, params)
                except Exception:  # 一条通知出错不能拖垮进程
                    log('notification %s failed:\n%s' % (method, traceback.format_exc()))
                continue
            try:
                result = connector.handle_request(method, params)
                output.send({'id': frame['id'], 'ok': True, 'result': result})
            except RequestError as exc:
                output.send({'id': frame['id'], 'ok': False, 'error': str(exc)})
            except Exception:
                log('request %s failed:\n%s' % (method, traceback.format_exc()))
                output.send({'id': frame['id'], 'ok': False, 'error': '连接程序内部错误'})
            if method == 'initialize':
                connector.start_link()  # 回复之后才去连演示 IM
            elif method == 'shutdown':
                break
    finally:
        connector.close()
        log('exiting')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
