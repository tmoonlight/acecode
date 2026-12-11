#!/usr/bin/env python3
"""本机 IM 通道实验室的启动器(Python 3.8+ 标准库)。

    python scripts/channel_lab/lab.py
        只运行演示 IM,并打印怎样把插件装进你平常用的 ACECode。
    python scripts/channel_lab/lab.py --acecode <acecode 可执行文件> [--open] [--plain-text]
        另外启动一个隔离的 ACECode daemon(私有的用户目录,只复制模型设置),
        装好插件、打开「演示 IM」通道,打印两个页面的地址。
    python scripts/channel_lab/lab.py --stop
        停止上面启动的东西(只停这里启动的进程)。

运行目录默认 %TEMP%/acecode-channel-lab,可用 --runtime-dir 换。复制过去的模型设置里有密钥,
只留在运行目录里,不会打印。
"""
from __future__ import annotations

import argparse
import json
import os
import socket
import subprocess
import sys
import time
import webbrowser
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.request import ProxyHandler, Request, build_opener

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import server as im  # noqa: E402

PLUGIN_DIR = HERE / 'plugin'
PLATFORM = 'channel-lab'
# 只从真实配置里复制这些键:模型、模型目录与网络代理。其余(MCP、技能、消息通道、Web)一概不带。
MODEL_KEYS = ('saved_models', 'default_model_name', 'provider', 'openai', 'copilot', 'codex',
              'context_window', 'models_dev', 'network')
HTTP = build_opener(ProxyHandler({}))
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)


class LabError(Exception):
    pass


def say(text=''):
    print(text, flush=True)


def free_port():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def http_json(url, data=None, timeout=10):
    body = None if data is None else json.dumps(data).encode('utf-8')
    request = Request(url, data=body, method='POST' if data is not None else 'GET',
                      headers={'Content-Type': 'application/json'} if data is not None else {})
    with HTTP.open(request, timeout=timeout) as response:
        return json.loads(response.read().decode('utf-8') or '{}')


# ---- 隔离的 ACECode 用户目录 ----

def real_data_dir():
    """用户真实的 ACECode 数据目录(认 data-dir.redirect.json 指针)。只读。"""
    home = os.environ.get('USERPROFILE') if os.name == 'nt' else os.environ.get('HOME')
    base = Path(home or '.') / '.acecode'
    redirect = base / 'data-dir.redirect.json'
    try:
        target = json.loads(redirect.read_text(encoding='utf-8-sig')).get('data_dir')
        if isinstance(target, str) and Path(target).is_absolute() and Path(target).is_dir():
            return Path(target)
    except (OSError, ValueError, AttributeError):
        pass
    return base


def profile_paths(runtime):
    profile = runtime / 'profile'
    return profile, profile / '.acecode', runtime / 'workspace'


def profile_env(profile):
    env = dict(os.environ)
    env['HOME'] = str(profile)
    if os.name == 'nt':
        env['USERPROFILE'] = str(profile)
        env['APPDATA'] = str(profile / 'AppData' / 'Roaming')
        env['LOCALAPPDATA'] = str(profile / 'AppData' / 'Local')
    return env


def prepare_profile(runtime, web_dir=None, image_limit_kb=None):
    profile, data_dir, workspace = profile_paths(runtime)
    for path in (data_dir, workspace, profile / 'AppData' / 'Roaming', profile / 'AppData' / 'Local'):
        path.mkdir(parents=True, exist_ok=True)
    source = real_data_dir() / 'config.json'
    try:
        real = json.loads(source.read_text(encoding='utf-8-sig')) if source.is_file() else {}
    except (OSError, ValueError):
        raise LabError('读不了你的 ACECode 配置:%s' % source)
    target = data_dir / 'config.json'
    try:
        config = json.loads(target.read_text(encoding='utf-8-sig')) if target.is_file() else {}
    except (OSError, ValueError):
        config = {}
    for key in MODEL_KEYS:
        config.pop(key, None)
        if key in real:
            config[key] = real[key]
    web = config.get('web')
    if isinstance(web, dict):
        web.pop('static_dir', None)  # 用 acecode 自带的页面,别指向某个检出目录里的旧前端
    if web_dir:
        # 改前端时用自己的构建(pnpm build 的输出目录),不必重新编 acecode。
        config.setdefault('web', {})['static_dir'] = str(Path(web_dir).resolve())
    config.pop('channel_images', None)
    if image_limit_kb:
        config['channel_images'] = {'max_base64_bytes': int(image_limit_kb) * 1024}
    im.write_json(target, config)
    if not config.get('saved_models'):
        say('提示:你的 ACECode 配置里没有已保存的模型,隔离的 ACECode 收得到消息但回复不了。')
    return profile_env(profile), workspace


def run_acecode(exe, args, env, cwd, timeout=60):
    try:
        done = subprocess.run([str(exe)] + args, env=env, cwd=str(cwd), stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout,
                              creationflags=NO_WINDOW)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise LabError('acecode %s 没有完成(%s)' % (args[0], type(exc).__name__))
    if done.returncode != 0:
        detail = (done.stderr or done.stdout).decode('utf-8', 'replace').strip().splitlines()[-3:]
        raise LabError('acecode %s 失败:%s' % (' '.join(args[:2]), ' / '.join(detail)))
    return done


def install_plugin(exe, env, workspace, runtime, plain):
    run_acecode(exe, ['plugin', 'add', str(PLUGIN_DIR)], env, workspace)
    run_acecode(exe, ['plugin', 'enable', PLATFORM], env, workspace)
    run_acecode(exe, ['plugin', 'set', PLATFORM, 'runtimeDir=%s' % runtime,
                      'plainText=%s' % ('true' if plain else 'false')], env, workspace)


# ---- daemon ----

class Daemon:
    def __init__(self, exe, env, runtime, workspace):
        self.exe, self.env, self.runtime, self.workspace = exe, env, runtime, workspace
        self.run_dir = runtime / 'daemon-run'
        self.port = free_port()
        self.url = 'http://127.0.0.1:%d' % self.port
        self.proc = None

    def start(self):
        log = (self.runtime / 'daemon.log').open('ab')
        kwargs = {'creationflags': NO_WINDOW} if os.name == 'nt' else {'start_new_session': True}
        try:
            self.proc = subprocess.Popen(
                [str(self.exe), 'daemon', '--foreground', '--port=%d' % self.port,
                 '--cwd=%s' % self.workspace, '--run-dir=%s' % self.run_dir],
                env=self.env, cwd=str(self.workspace), stdin=subprocess.DEVNULL, stdout=log,
                stderr=subprocess.STDOUT, **kwargs)
        finally:
            log.close()
        im.write_json(self.runtime / 'lab.json', {'daemon_pid': self.proc.pid, 'daemon_url': self.url,
                                                   'acecode': str(self.exe), 'run_dir': str(self.run_dir)})
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise LabError('ACECode daemon 启动后退出了,详见 %s' % (self.runtime / 'daemon.log'))
            try:
                http_json(self.url + '/api/health', timeout=2)
                return
            except (OSError, URLError, ValueError):
                time.sleep(0.3)
        raise LabError('等 ACECode daemon 启动超时,详见 %s' % (self.runtime / 'daemon.log'))

    def enable_channel(self):
        """打开「演示 IM」卡片;刚装的插件可能要几秒才出现在通道列表里。"""
        deadline = time.monotonic() + 20
        last = ''
        while time.monotonic() < deadline:
            try:
                http_json(self.url + '/api/channels', timeout=10)  # 顺带让 daemon 重新扫描插件
                return http_json(self.url + '/api/channels/%s/enabled' % PLATFORM, {'enabled': True}, timeout=15)
            except HTTPError as exc:
                last = 'HTTP %d' % exc.code
            except (OSError, URLError, ValueError) as exc:
                last = type(exc).__name__
            time.sleep(1)
        raise LabError('这个 ACECode 打不开「%s」通道(%s);它可能还不支持插件里的消息通道' % (PLATFORM, last))

    def stop(self):
        if self.proc is None or self.proc.poll() is not None:
            return
        stop_daemon_by_run_dir(self.exe, self.env, self.run_dir)
        try:
            self.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.proc.terminate()  # 只结束这里启动的那个进程
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        say('隔离的 ACECode 已停止。')


def stop_daemon_by_run_dir(exe, env, run_dir):
    """daemon stop 只认 --run-dir 里的运行文件,所以只会停这里启动的 daemon。"""
    try:
        subprocess.run([str(exe), 'daemon', 'stop', '--run-dir=%s' % run_dir], env=env, timeout=20,
                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       creationflags=NO_WINDOW)
    except (OSError, subprocess.TimeoutExpired):
        pass


def stop_leftover_daemon(runtime):
    """lab.py 意外退出、没来得及收尾时,--stop 按 lab.json 停掉它启动的 daemon。"""
    record = runtime / 'lab.json'
    try:
        info = json.loads(record.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return False
    profile, _, _ = profile_paths(runtime)
    stop_daemon_by_run_dir(info.get('acecode', ''), profile_env(profile), info.get('run_dir', ''))
    try:
        record.unlink()
    except OSError:
        pass
    say('已请求停止隔离的 ACECode。')
    return True


def wait_connector(lab, seconds=20):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        with lab.lock:
            if lab.connector_live:
                return True
        time.sleep(0.2)
    return False


# ---- 入口 ----

def main(argv=None):
    try:
        sys.stdout.reconfigure(errors='replace')
    except AttributeError:
        pass
    parser = argparse.ArgumentParser(description='本机 IM 通道实验室')
    parser.add_argument('--acecode', type=Path, help='另外启动一个隔离的 ACECode daemon(acecode 可执行文件的路径)')
    parser.add_argument('--open', action='store_true', help='在浏览器里打开演示 IM')
    parser.add_argument('--plain-text', action='store_true', help='连接程序不声明卡片与流式,看纯文本兜底(配合 --acecode)')
    parser.add_argument('--port', type=int, default=im.DEFAULT_PORT, help='演示 IM 的端口(默认 39123)')
    parser.add_argument('--web-dir', type=Path, help='隔离的 ACECode 改用这个网页构建目录(pnpm build 的输出)')
    parser.add_argument('--image-limit-kb', type=int,
                        help='图片消息 base64 后的上限(KB,默认 300),调小可以看到自动减色与降分辨率')
    parser.add_argument('--runtime-dir', type=Path, default=im.default_runtime_dir(), help='运行目录')
    parser.add_argument('--stop', action='store_true', help='停止这个运行目录里的演示 IM 与它启动的 ACECode')
    args = parser.parse_args(argv)
    runtime = args.runtime_dir.resolve()

    if args.stop:
        if im.request_stop(runtime) == 0:
            return 0
        return 0 if stop_leftover_daemon(runtime) else 1

    if not args.acecode:
        def ready(lab):
            say('演示 IM:  %s/' % lab.url)
            say('运行目录: %s' % runtime)
            say()
            say('把插件装进你平常用的 ACECode:')
            say('  acecode plugin add "%s"' % PLUGIN_DIR)
            if runtime != im.default_runtime_dir().resolve():
                say('  acecode plugin set %s "runtimeDir=%s"' % (PLATFORM, runtime))
            say('然后在 ACECode 的 设置 > 集成 > 消息通道 里连接「演示 IM」。')
            say()
            say('按 Ctrl+C 停止。')
            if args.open:
                webbrowser.open(lab.url + '/')
        return im.serve(runtime, args.port, ready)

    try:
        exe = args.acecode.resolve(strict=True)
    except OSError:
        say('找不到 %s' % args.acecode)
        return 1
    holder = {}

    def ready(lab):
        say('演示 IM:  %s/' % lab.url)
        try:
            env, workspace = prepare_profile(runtime, args.web_dir, args.image_limit_kb)
            install_plugin(exe, env, workspace, runtime, args.plain_text)
            daemon = holder['daemon'] = Daemon(exe, env, runtime, workspace)
            daemon.start()
            say('ACECode:  %s/' % daemon.url)
            daemon.enable_channel()
        except LabError as exc:
            say('启动失败:%s' % exc)
            return False
        if wait_connector(lab):
            say('「演示 IM」通道已连上%s。' % (',纯文本模式' if args.plain_text else ''))
        else:
            say('通道已打开,但连接程序还没连上;日志在隔离用户目录的 plugins/data/%s/connector.log。' % PLATFORM)
        say('运行目录: %s' % runtime)
        say('按 Ctrl+C 停止,或运行 python scripts/channel_lab/lab.py --stop。')
        if args.open:
            webbrowser.open(lab.url + '/')
        return True

    def cleanup():
        daemon = holder.get('daemon')
        if daemon is not None:
            daemon.stop()
        try:
            (runtime / 'lab.json').unlink()
        except OSError:
            pass

    return im.serve(runtime, args.port, ready, cleanup)


if __name__ == '__main__':
    sys.exit(main())
