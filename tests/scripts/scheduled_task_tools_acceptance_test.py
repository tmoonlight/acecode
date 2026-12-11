#!/usr/bin/env python3
"""对话里查看 / 修改 / 删除定时任务的真实 daemon 验收。

用法:
    python -I tests/scripts/scheduled_task_tools_acceptance_test.py --binary <acecode 可执行文件>

隔离环境:临时用户目录、临时工作区、临时 run 目录;模型由本文件里的假 OpenAI 兼容服务
扮演,不访问外网。会话用完全访问权限(yolo),这样审批门不弹确认,看到的提问只可能来自
工具自己。核对的路径:
  1. 没加载 scheduled-task 技能时,四个定时任务工具不在工具表里,但技能索引里列着它们;
  2. 加载技能后四个工具出现,list_scheduled_tasks 能读到页面上建的任务;
  3. 只改时间:不提问,模型夹带的 permission_mode 不生效;
  4. 改提示词:向用户提问,用户选「保存修改」后才保存,工具行摘要带任务名;
  5. 停用:不提问;
  6. 删除:用户选「保留」时任务还在,选「删除」后任务消失。

假模型按用户消息里的 `CALL: <工具名> <JSON 参数>` 逐行发起工具调用,全部调用完回一句文本。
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
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# -I 模式下脚本目录不在 sys.path 里,按路径加载同目录验收脚本里的通用辅助。
_spec = importlib.util.spec_from_file_location(
    "auto_review_acceptance_test", Path(__file__).resolve().with_name("auto_review_acceptance_test.py"))
shared = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shared)
MiniWs, http, check, free_port = shared.MiniWs, shared.http, shared.check, shared.free_port
wait_idle, tool_messages, send, text_of, RESULTS = (
    shared.wait_idle, shared.tool_messages, shared.send, shared.text_of, shared.RESULTS)

TOOLS = ["create_scheduled_task", "list_scheduled_tasks", "update_scheduled_task", "delete_scheduled_task"]
LOG = []
LOCK = threading.Lock()


def planned_calls(messages):
    """最后一条带 CALL 行的用户消息里的调用清单,以及它之后已经有几条工具结果。"""
    for index in range(len(messages) - 1, -1, -1):
        message = messages[index]
        if message.get("role") != "user" or "CALL: " not in text_of(message):
            continue
        calls = []
        for line in text_of(message).splitlines():
            if line.startswith("CALL: "):
                name, _, arguments = line[len("CALL: "):].partition(" ")
                calls.append((name, arguments.strip() or "{}"))
        done = sum(1 for later in messages[index + 1:] if later.get("role") == "tool")
        return calls, done
    return [], 0


class FakeModel(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _send_json(self, status, body):
        data = json.dumps(body).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _send_sse(self, chunks):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        for chunk in chunks:
            self.wfile.write(("data: " + json.dumps(chunk) + "\n\n").encode("utf-8"))
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()
        self.close_connection = True

    def _reply(self, stream, model, text=None, call=None):
        usage = {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}
        finish = "tool_calls" if call else "stop"
        message = {"role": "assistant", "content": text}
        if call:
            message["tool_calls"] = [call]
        if not stream:
            return self._send_json(200, {"id": "c", "object": "chat.completion", "model": model, "choices": [
                {"index": 0, "finish_reason": finish, "message": message}], "usage": usage})
        delta = {"role": "assistant", "content": text} if not call else \
            {"role": "assistant", "tool_calls": [{"index": 0, **call}]}
        return self._send_sse([
            {"id": "c", "object": "chat.completion.chunk", "model": model,
             "choices": [{"index": 0, "delta": delta, "finish_reason": None}]},
            {"id": "c", "object": "chat.completion.chunk", "model": model,
             "choices": [{"index": 0, "delta": {}, "finish_reason": finish}], "usage": usage},
        ])

    def do_GET(self):
        if self.path == "/__log":
            with LOCK:
                return self._send_json(200, LOG)
        if self.path == "/__reset":
            with LOCK:
                LOG.clear()
            return self._send_json(200, {"ok": True})
        return self._send_json(200, {"data": [{"id": "main-model"}]})

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        messages = body.get("messages", [])
        stream = bool(body.get("stream"))
        model = body.get("model", "")
        offered = [(tool.get("function") or {}).get("name", "") for tool in body.get("tools") or []]
        if not offered:
            return self._reply(stream, model, text="side reply")
        everything = "\n".join(text_of(message) for message in messages)
        with LOCK:
            LOG.append({"offered": [name for name in offered if name in TOOLS],
                        "indexed": [name for name in TOOLS
                                    if "- `%s` (load skill `scheduled-task`)" % name in everything]})
        calls, done = planned_calls(messages)
        if done >= len(calls):
            return self._reply(stream, model, text="done")
        name, arguments = calls[done]
        return self._reply(stream, model, call={"id": "call_%d" % len(messages), "type": "function",
                                                "function": {"name": name, "arguments": arguments}})


def requests_of(base):
    return http("GET", base + "/__log")[1]


def call_line(tool, arguments=None):
    return "CALL: %s %s" % (tool, json.dumps(arguments or {}, ensure_ascii=False))


def run_turn(url, token, session, text, answers=None):
    """发一条消息并等回合结束。answers 给了就在 WebSocket 上等提问并作答,返回收到的题目。"""
    asked = []
    ws = None
    if answers is not None:
        ws = MiniWs("127.0.0.1", int(url.rsplit(":", 1)[1]), f"/ws/sessions/_multiplex?token={token}")
        ws.send_json({"type": "subscribe", "payload": {"session_id": session, "since": 0}})
    send(url, token, session, text)
    if ws:
        frame = ws.wait_for(lambda item: item.get("type") == "question_request", 40)
        payload = (frame or {}).get("payload") or {}
        asked = payload.get("questions") or []
        if frame:
            ws.send_json({"type": "question_answer", "payload": {
                "session_id": session, "request_id": payload.get("request_id", ""), "cancelled": False,
                "answers": [{"question_id": question.get("id", ""),
                             "selected": [answers[question.get("id", "")]]}
                            for question in asked if question.get("id", "") in answers]}})
    snapshot = wait_idle(url, token, session)
    if ws:
        ws.close()
    return snapshot, asked


def last_tool(snapshot):
    tools = tool_messages(snapshot)
    return tools[-1] if tools else {}


def result_of(message):
    try:
        return json.loads(message.get("content") or "")
    except ValueError:
        return {}


def run_checks(url, token, base):
    # 页面“手动添加”的那条路:直接走 REST 建一个任务。
    status, task = http("POST", url + "/api/loops", {
        "name": "每日早报", "prompt": "汇总昨天的提交", "model_name": "main", "permission_mode": "yolo",
        "schedule": {"kind": "period", "period": "daily", "hour": 9, "minute": 0}}, token=token)
    task_id = (task or {}).get("id") or ""
    check("task created through the manual REST route", status == 201 and task_id, (status, task))

    status, created = http("POST", url + "/api/sessions", {"permission_mode": "yolo", "model": "main"}, token=token)
    session = (created or {}).get("session_id") or ""
    check("session created with full access", status in (200, 201) and session, (status, created))

    # 1. 没加载技能:工具不在工具表里,技能索引里列着四个工具
    http("GET", base + "/__reset")
    run_turn(url, token, session, "hello")
    first = (requests_of(base) or [{}])[0]
    check("gate: scheduled task tools are hidden before the skill loads", first.get("offered") == [], first)
    check("gate: the skills index lists all four tools", first.get("indexed") == TOOLS, first)

    # 2. 加载技能后四个工具都出现,列表读到任务
    http("GET", base + "/__reset")
    snapshot, _ = run_turn(url, token, session, "\n".join([
        call_line("skill_view", {"name": "scheduled-task"}), call_line("list_scheduled_tasks")]))
    offered = [entry.get("offered") for entry in requests_of(base)]
    check("gate: all four tools appear once the skill is loaded",
          len(offered) >= 2 and offered[0] == [] and sorted(offered[1]) == sorted(TOOLS), offered)
    listed = result_of(last_tool(snapshot))
    found = [item for item in listed.get("tasks", []) if item.get("id") == task_id]
    check("list: the task is listed with its schedule summary and next run",
          found and found[0].get("name") == "每日早报" and found[0].get("schedule_summary") == "每天 09:00"
          and "next_run_local" in found[0], listed)

    # 3. 只改时间:不提问;夹带的 permission_mode 不生效
    schedule = dict(found[0]["schedule"], hour=8) if found else {}
    snapshot, _ = run_turn(url, token, session, call_line(
        "update_scheduled_task", {"id": task_id, "schedule": schedule, "permission_mode": "default"}))
    message = last_tool(snapshot)
    _, saved = http("GET", f"{url}/api/loops/{task_id}", token=token)
    check("update: a schedule-only change is saved without asking",
          result_of(message).get("updated") is True and saved["schedule"]["hour"] == 8, message)
    check("update: permission_mode passed by the model is ignored", saved.get("permission_mode") == "yolo", saved)
    metadata = message.get("metadata") or {}
    check("update: the result carries the task name for the tool row",
          (metadata.get("tool_summary") or {}).get("object") == "每日早报"
          and (metadata.get("scheduled_task") or {}).get("name") == "每日早报", metadata)

    # 4. 改提示词:先问用户,选“保存修改”才保存
    snapshot, asked = run_turn(url, token, session, call_line(
        "update_scheduled_task", {"id": task_id, "prompt": "汇总昨天的提交和未解决的问题"}),
        answers={"scheduled-task-update": "save"})
    check("update: changing the prompt asks the user and names the task",
          len(asked) == 1 and asked[0].get("id") == "scheduled-task-update" and "每日早报" in asked[0].get("text", ""),
          asked)
    _, saved = http("GET", f"{url}/api/loops/{task_id}", token=token)
    check("update: the prompt is saved after the user confirms",
          saved.get("prompt") == "汇总昨天的提交和未解决的问题", saved)

    # 5. 停用:不提问
    snapshot, _ = run_turn(url, token, session, call_line(
        "update_scheduled_task", {"id": task_id, "enabled": False}))
    _, saved = http("GET", f"{url}/api/loops/{task_id}", token=token)
    check("update: pausing needs no confirmation",
          result_of(last_tool(snapshot)).get("updated") is True and saved.get("enabled") is False, saved)

    # 6. 删除:选“保留”任务还在,选“删除”才删
    delete = call_line("delete_scheduled_task", {"id": task_id})
    snapshot, asked = run_turn(url, token, session, delete, answers={"scheduled-task-delete": "keep"})
    kept = last_tool(snapshot)
    check("delete: the user is asked before anything is removed",
          len(asked) == 1 and asked[0].get("id") == "scheduled-task-delete", asked)
    check("delete: choosing to keep leaves the task in place",
          result_of(kept).get("error") == "DECLINED"
          and http("GET", f"{url}/api/loops/{task_id}", token=token)[0] == 200, kept)
    snapshot, _ = run_turn(url, token, session, delete, answers={"scheduled-task-delete": "delete"})
    check("delete: confirming removes the task",
          result_of(last_tool(snapshot)).get("deleted") is True
          and http("GET", f"{url}/api/loops/{task_id}", token=token)[0] == 404, last_tool(snapshot))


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
    binary = args.binary.resolve()

    # 短的真实路径,避开目录联接与 MAX_PATH。
    temp_base = binary.anchor if os.name == "nt" else None
    with tempfile.TemporaryDirectory(prefix="ace-sched-", dir=temp_base) as temporary:
        root = Path(temporary)
        package = root / "package"
        package.mkdir()
        staged = package / binary.name
        shutil.copy2(binary, staged)
        for resource in ["seed", "models_dev"]:
            shutil.copytree(ROOT / "assets" / resource, package / "share/acecode" / resource)
        profile = root / "profile"
        (profile / ".acecode").mkdir(parents=True)
        (profile / "AppData").mkdir()
        workspace = root / "workspace"
        workspace.mkdir()

        model_port = free_port()
        base = f"http://127.0.0.1:{model_port}"
        config = {"saved_models": [{"name": "main", "provider": "openai", "base_url": base + "/v1",
                                    "api_key": "fixture", "model": "main-model"}],
                  "default_model_name": "main", "sandbox": {"enabled": False},
                  "migrations": {"disable_sandbox_once": True}, "network": {"proxy_mode": "off"}}
        (profile / ".acecode" / "config.json").write_text(json.dumps(config, indent=2), encoding="utf-8")

        env = {**os.environ, "HOME": str(profile), "USERPROFILE": str(profile),
               "APPDATA": str(profile / "AppData"), "LOCALAPPDATA": str(profile / "AppData"),
               "NO_PROXY": "127.0.0.1,localhost", "HTTP_PROXY": "", "HTTPS_PROXY": "", "ALL_PROXY": ""}
        fake = subprocess.Popen([sys.executable, "-I", str(Path(__file__).resolve()), "--serve-fake", str(model_port)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        port = free_port()
        url = f"http://127.0.0.1:{port}"
        token = "sched-accept-fixture"
        log_path = root / "daemon.log"
        daemon = None
        try:
            with log_path.open("wb") as log:
                daemon = subprocess.Popen([str(staged), "daemon", "--foreground", f"--port={port}",
                                           f"--token={token}", f"--cwd={workspace}", f"--run-dir={root / 'run'}"],
                                          cwd=workspace, env=env, stdout=log, stderr=subprocess.STDOUT)
                deadline = time.monotonic() + 40
                while True:
                    try:
                        if http("GET", url + "/api/health", token=token, timeout=1)[0] == 200:
                            break
                    except Exception:
                        pass
                    if daemon.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("daemon did not start")
                    time.sleep(0.3)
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
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
