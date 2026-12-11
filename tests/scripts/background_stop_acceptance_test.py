#!/usr/bin/env python3
"""停止主任务 / 停止后台任务时谁会停、会话会不会被叫醒的真实 daemon 验收。

用法:
    python -I tests/scripts/background_stop_acceptance_test.py --binary <acecode 可执行文件>

隔离环境:临时用户目录、临时工作区、临时 run 目录;模型由本文件里的假 OpenAI 兼容服务扮演。
核对的路径(规则见 docs/background-tasks.md「停止与叫醒」):
  1. 会话空闲时用户停掉后台命令:不请求模型,只留一条记录;下一条消息里模型先看到记录;
  2. 后台命令自然结束:照常叫醒空闲会话;
  3. 停止主任务:后台子代理一起停,后台命令继续跑;命令之后跑完也不叫醒;
  4. 单独停一个子代理:它启动的后台命令一起停,父会话不被叫醒。

假模型只看最后一条真正的用户消息。以 SCRIPT 开头时,逐行执行 `CALL: <工具名> <JSON 参数>`,
调用完后有 HOLD 行就一直不回复(等着被停止),否则回一句 done;其它消息直接回 done。
"""
import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# -I 模式下脚本目录不在 sys.path 里,按路径加载同目录验收脚本里的通用辅助。
_spec = importlib.util.spec_from_file_location(
    "auto_review_acceptance_test", Path(__file__).resolve().with_name("auto_review_acceptance_test.py"))
shared = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shared)
MiniWs, http, check, free_port = shared.MiniWs, shared.http, shared.check, shared.free_port
wait_idle, send, text_of, RESULTS = shared.wait_idle, shared.send, shared.text_of, shared.RESULTS

LOG = []
LOCK = threading.Lock()


def sleeper(seconds):
    return f"ping -n {seconds + 1} 127.0.0.1 >nul" if os.name == "nt" else f"sleep {seconds}"


def script(*calls, hold=False):
    lines = ["SCRIPT"] + ["CALL: %s %s" % (tool, json.dumps(arguments)) for tool, arguments in calls]
    return "\n".join(lines + (["HOLD"] if hold else []))


class FakeModel(shared.FakeModel):
    def _reply_call(self, name, arguments, call_id, model):
        call = {"index": 0, "id": call_id, "type": "function", "function": {"name": name, "arguments": arguments}}
        chunk = {"id": "c", "object": "chat.completion.chunk", "model": model}
        self._send_sse([
            {**chunk, "choices": [{"index": 0, "delta": {"role": "assistant", "tool_calls": [call]},
                                   "finish_reason": None}]},
            {**chunk, "choices": [{"index": 0, "delta": {}, "finish_reason": "tool_calls"}],
             "usage": {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}},
        ])

    def do_GET(self):
        with LOCK:
            return self._send_json(200, LOG)

    def _hold(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        try:
            for _ in range(600):
                self.wfile.write(b": waiting\n\n")
                self.wfile.flush()
                time.sleep(0.1)
        except OSError:
            pass

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        messages, stream, model = body.get("messages", []), bool(body.get("stream")), body.get("model", "")
        if not body.get("tools"):
            return self._reply_text("side reply", stream, model)
        users = [(index, text_of(message)) for index, message in enumerate(messages) if message.get("role") == "user"]
        with LOCK:
            LOG.append({"users": [text for _, text in users]})
        index, text = next(((i, t) for i, t in reversed(users) if not t.startswith("<")), (0, ""))
        lines = text.splitlines()
        calls = [line[len("CALL: "):].partition(" ") for line in lines if line.startswith("CALL: ")] \
            if text.startswith("SCRIPT") else []
        done = sum(1 for later in messages[index + 1:] if later.get("role") == "tool")
        if done < len(calls):
            name, _, arguments = calls[done]
            return self._reply_call(name, arguments, "call_%d" % len(messages), model)
        if text.startswith("SCRIPT") and "HOLD" in lines:
            return self._hold()
        return self._reply_text("done", stream, model)


class Client:
    def __init__(self, url, token, base):
        self.url, self.token, self.base = url, token, base

    def get(self, path):
        return http("GET", self.url + path, token=self.token)[1] or {}

    def requests(self):
        return http("GET", self.base)[1]

    def new_session(self):
        status, created = http("POST", self.url + "/api/sessions",
                               {"permission_mode": "yolo", "model": "main", "swarm_mode": "star"}, token=self.token)
        session = (created or {}).get("session_id") or ""
        check("session created", status in (200, 201) and session, (status, created))
        return session

    def tasks(self, session):
        return self.get(f"/api/sessions/{session}/background-tasks").get("tasks", [])

    def task(self, session, kind):
        return next((task for task in self.tasks(session) if task["kind"] == kind), {})

    def notices(self, session):
        messages = self.get(f"/api/sessions/{session}/messages").get("messages", [])
        return [m for m in messages if (m.get("metadata") or {}).get("background_task")]

    def stop(self, session):
        """页面的停止按钮:先订阅这个会话,再发 abort。"""
        ws = MiniWs("127.0.0.1", int(self.url.rsplit(":", 1)[1]), f"/ws/sessions/_multiplex?token={self.token}")
        ws.send_json({"type": "subscribe", "payload": {"session_id": session, "since": 0}})
        ws.wait_for(lambda frame: frame.get("type") == "subscribe_ack", 10)
        ws.send_json({"type": "abort", "payload": {"session_id": session}})
        wait_for(lambda: not self.busy(session), 10)
        ws.close()

    def busy(self, session):
        return bool(self.get(f"/api/sessions/{session}/messages").get("busy"))


def wait_for(ready, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if ready():
            return True
        time.sleep(0.1)
    return bool(ready())


def task_meta(notice):
    return notice["metadata"]["background_task"]


def stays_quiet(client, session, before, seconds=2.5):
    """这段时间里没有新的模型请求,会话也没有变忙。"""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if len(client.requests()) != before or client.busy(session):
            return False
        time.sleep(0.1)
    return True


def check_manual_stop(client):
    session = client.new_session()
    send(client.url, client.token, session, script(("bash", {"command": sleeper(60), "run_in_background": True})))
    wait_idle(client.url, client.token, session)
    task = client.task(session, "shell")
    check("manual stop: the command runs in the background", task.get("state") == "running", task)
    before = len(client.requests())
    status, body = http("POST", f"{client.url}/api/sessions/{session}/background-tasks/{task.get('id')}/stop", {},
                        token=client.token)
    check("manual stop: accepted", status == 200, (status, body))
    check("manual stop: a record is written", wait_for(lambda: len(client.notices(session)) == 1))
    check("manual stop: the idle session is not woken", stays_quiet(client, session, before))
    notice = (client.notices(session) or [{"metadata": {"background_task": {}}, "content": ""}])[0]
    check("manual stop: the record says the user stopped it, with times",
          task_meta(notice).get("stop_reason") == "user" and task_meta(notice).get("recorded") is True
          and "The user stopped it after" in notice["content"] and "Ended: 20" in notice["content"], notice)

    send(client.url, client.token, session, "what next?")
    wait_idle(client.url, client.token, session)
    users = client.requests()[-1]["users"]
    notice_at = next((i for i, text in enumerate(users) if "The user stopped it after" in text), -1)
    question_at = next((i for i, text in enumerate(users) if text == "what next?"), -1)
    check("manual stop: the model reads the record before the next message", 0 <= notice_at < question_at, users[-3:])


def check_natural_end(client):
    session = client.new_session()
    send(client.url, client.token, session, script(("bash", {"command": sleeper(3), "run_in_background": True})))
    wait_idle(client.url, client.token, session)
    before = len(client.requests())
    check("natural end: the idle session is woken", wait_for(lambda: len(client.requests()) == before + 1, 20))
    check("natural end: the notice is not marked as recorded only",
          wait_for(lambda: len(client.notices(session)) == 1)
          and not task_meta(client.notices(session)[0]).get("recorded"), client.notices(session))


def check_stop_main(client):
    session = client.new_session()
    before = len(client.requests())
    send(client.url, client.token, session, script(
        ("bash", {"command": sleeper(12), "run_in_background": True}),
        ("spawn_subagent", {"prompt": script(hold=True), "wait": False}), hold=True))
    # 主会话 3 次请求(两次工具调用 + 卡住的那次),子代理 1 次。
    check("stop main: main turn and subagent are both running",
          wait_for(lambda: len(client.requests()) == before + 4, 20), len(client.requests()) - before)
    child = client.task(session, "agent").get("id", "")
    check("stop main: the subagent is busy", child and client.busy(child), client.tasks(session))
    client.stop(session)
    check("stop main: the main session stops", wait_for(lambda: not client.busy(session), 10))
    check("stop main: the subagent stops too",
          wait_for(lambda: client.task(session, "agent").get("state") == "stopped", 10)
          and not client.busy(child), client.tasks(session))
    check("stop main: the background command keeps running",
          client.task(session, "shell").get("state") == "running", client.tasks(session))
    quiet_from = len(client.requests())
    check("stop main: the command finishes on its own later",
          wait_for(lambda: client.task(session, "shell").get("state") == "completed", 25), client.tasks(session))
    check("stop main: nothing wakes the stopped session", stays_quiet(client, session, quiet_from))
    metas = {task_meta(notice)["kind"]: (task_meta(notice), notice["content"]) for notice in client.notices(session)}
    agent, shell = metas.get("agent", ({}, "")), metas.get("shell", ({}, ""))
    check("stop main: the subagent record says it was stopped with the work",
          agent[0].get("stop_reason") == "work_stopped" and agent[0].get("recorded") is True, agent)
    check("stop main: the command record says when the user stopped the work",
          shell[0].get("state") == "completed" and shell[0].get("recorded") is True
          and "The user stopped your work at 20" in shell[1], shell)


def check_stop_subagent(client):
    session = client.new_session()
    before = len(client.requests())
    child_script = script(("bash", {"command": sleeper(60), "run_in_background": True}), hold=True)
    send(client.url, client.token, session, script(("spawn_subagent", {"prompt": child_script, "wait": False})))
    # 主会话 2 次请求,子代理 2 次。
    check("stop subagent: the subagent started its own command",
          wait_for(lambda: len(client.requests()) == before + 4, 20), len(client.requests()) - before)
    wait_idle(client.url, client.token, session)
    child = client.task(session, "agent").get("id", "")
    check("stop subagent: its command is running", client.task(child, "shell").get("state") == "running",
          client.tasks(child))
    quiet_from = len(client.requests())
    client.stop(child)
    check("stop subagent: it stops together with its command",
          wait_for(lambda: client.task(session, "agent").get("state") == "stopped", 10)
          and client.task(child, "shell").get("state") == "stopped", (client.tasks(session), client.tasks(child)))
    check("stop subagent: neither session is woken",
          stays_quiet(client, session, quiet_from) and not client.busy(child))
    notices = client.notices(session)
    check("stop subagent: the parent has one record naming the user",
          len(notices) == 1 and task_meta(notices[0]).get("stop_reason") == "user"
          and task_meta(notices[0]).get("recorded") is True, notices)


def run_with_daemon(binary, run_checks):
    # 短的真实路径,避开目录联接与 MAX_PATH。
    with tempfile.TemporaryDirectory(prefix="ace-bgstop-", dir=binary.anchor if os.name == "nt" else None,
                                     ignore_cleanup_errors=True) as temporary:
        root = Path(temporary)
        staged = root / "package" / binary.name
        staged.parent.mkdir()
        shutil.copy2(binary, staged)
        for resource in ["seed", "models_dev"]:
            shutil.copytree(ROOT / "assets" / resource, staged.parent / "share/acecode" / resource)
        profile, workspace = root / "profile", root / "workspace"
        for directory in (profile / ".acecode", profile / "AppData", workspace):
            directory.mkdir(parents=True)
        model_port, port = free_port(), free_port()
        base, url = f"http://127.0.0.1:{model_port}", f"http://127.0.0.1:{port}"
        (profile / ".acecode" / "config.json").write_text(json.dumps({
            "saved_models": [{"name": "main", "provider": "openai", "base_url": base + "/v1",
                              "api_key": "fixture", "model": "main-model"}],
            "default_model_name": "main", "sandbox": {"enabled": False},
            "migrations": {"disable_sandbox_once": True}, "network": {"proxy_mode": "off"}}), encoding="utf-8")
        env = {**os.environ, "HOME": str(profile), "USERPROFILE": str(profile),
               "APPDATA": str(profile / "AppData"), "LOCALAPPDATA": str(profile / "AppData"),
               "NO_PROXY": "127.0.0.1,localhost", "HTTP_PROXY": "", "HTTPS_PROXY": "", "ALL_PROXY": ""}
        token, log_path, daemon = "bg-stop-fixture", root / "daemon.log", None
        fake = subprocess.Popen([sys.executable, "-I", str(Path(__file__).resolve()), "--serve-fake", str(model_port)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            with log_path.open("wb") as log:
                daemon = subprocess.Popen([str(staged), "daemon", "--foreground", f"--port={port}",
                                           f"--token={token}", f"--cwd={workspace}", f"--run-dir={root / 'run'}"],
                                          cwd=workspace, env=env, stdout=log, stderr=subprocess.STDOUT)

                def healthy():
                    if daemon.poll() is not None:
                        raise RuntimeError("daemon exited during startup")
                    try:
                        return http("GET", url + "/api/health", token=token, timeout=1)[0] == 200
                    except OSError:
                        return False
                if not wait_for(healthy, 40):
                    raise RuntimeError("daemon did not start")
                run_checks(url, token, base)
        finally:
            if daemon and daemon.poll() is None:
                daemon.terminate()
                try:
                    daemon.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    daemon.kill()
            fake.terminate()
            if any(not ok for _, ok in RESULTS) and log_path.exists():
                print("---- daemon log tail ----\n" + log_path.read_text(encoding="utf-8", errors="replace")[-3000:])
    failed = [name for name, ok in RESULTS if not ok]
    print(f"\n{len(RESULTS) - len(failed)}/{len(RESULTS)} checks passed")
    return 1 if failed or not RESULTS else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--serve-fake", type=int, metavar="PORT")
    args = parser.parse_args()
    if args.serve_fake:
        ThreadingHTTPServer(("127.0.0.1", args.serve_fake), FakeModel).serve_forever()
        return 0
    if not args.binary:
        parser.error("--binary is required")

    def run_checks(url, token, base):
        client = Client(url, token, base)
        check_manual_stop(client)
        check_natural_end(client)
        check_stop_main(client)
        check_stop_subagent(client)

    return run_with_daemon(args.binary.resolve(), run_checks)


if __name__ == "__main__":
    sys.exit(main())
