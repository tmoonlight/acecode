#!/usr/bin/env python3
"""侧边对话在模型服务出问题时的真实 daemon 验收(用户反馈「没有任何回复」)。

用法:
    python -I tests/scripts/side_chat_failures_acceptance_test.py --binary <acecode 可执行文件>

隔离环境:临时用户目录、临时工作区、临时 run 目录;模型由本文件里的假 OpenAI 兼容服务扮演,
不访问外网。各场景用各自的连接同时跑,约 20 秒。核对的路径:
  1. 503 / 429 / 断流:每次重试都带着原因、次数和等待时长推给窗口;恢复后正常答完;
  2. 回空:自动重试,第二次有回答就正常结束;一直为空则以 SIDE_CHAT_EMPTY_RESPONSE 结束;
  3. 先说半句、查了文件、最后一步为空:不当成答完;
  4. 失败在 daemon 日志里各有一行。

假模型按问题里的 `CASE:<名字>` 决定怎么回。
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
_spec = importlib.util.spec_from_file_location(
    "auto_review_acceptance_test", Path(__file__).resolve().with_name("auto_review_acceptance_test.py"))
shared = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shared)
http, check, text_of = shared.http, shared.check, shared.text_of

CALLS = {}
LOCK = threading.Lock()


def current_case(messages):
    """最后一条带 CASE 的用户消息的场景名,以及它之后有几条工具结果。"""
    for index in range(len(messages) - 1, -1, -1):
        if messages[index].get("role") == "user" and "CASE:" in text_of(messages[index]):
            name = text_of(messages[index]).split("CASE:", 1)[1].split()[0]
            return name, sum(1 for later in messages[index + 1:] if later.get("role") == "tool")
    return "", 0


class FakeModel(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def _json(self, status, body):
        data = json.dumps(body).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _stream(self, deltas, finish="stop", complete=True):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        chunks = [(delta, None) for delta in deltas] + ([({}, finish)] if complete else [])
        for delta, reason in chunks:
            chunk = {"id": "c", "object": "chat.completion.chunk", "model": "m",
                     "choices": [{"index": 0, "delta": delta, "finish_reason": reason}]}
            self.wfile.write(("data: " + json.dumps(chunk) + "\n\n").encode("utf-8"))
        if complete:
            self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()

    def do_GET(self):
        self._json(200, {"data": [{"id": "main-model"}]})

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b"{}")
        messages = body.get("messages", [])
        case, tool_results = current_case(messages)
        with LOCK:
            CALLS[case] = CALLS.get(case, 0) + 1
            attempt = CALLS[case]
        if not body.get("stream"):
            return self._json(200, {"id": "c", "object": "chat.completion", "model": "m", "choices": [
                {"index": 0, "finish_reason": "stop", "message": {"role": "assistant", "content": "ok"}}]})
        answer = [{"role": "assistant", "content": "answer:" + (case or "hello")}]
        thinking = [{"role": "assistant", "reasoning_content": "thinking"}]
        if case in ("http503", "http429", "cut") and attempt <= 2:
            if case == "cut":
                return self._stream([{"role": "assistant", "content": "half"}], complete=False)
            return self._json(int(case[4:]), {"error": {"message": "try later"}})
        if case == "empty_once" and attempt == 1:
            return self._stream(thinking)
        if case == "empty_always":
            return self._stream(thinking, "length")
        if case.startswith("preamble"):
            if not tool_results:
                return self._stream([{"role": "assistant", "content": "let me look"}, {"tool_calls": [
                    {"index": 0, "id": "call_1", "type": "function",
                     "function": {"name": "glob", "arguments": "{\"pattern\": \"*.md\"}"}}]}], "tool_calls")
            if case == "preamble_always" or attempt == 2:
                return self._stream(thinking)
        return self._stream(answer)


def ask(port, token, session, case, results, limit=30):
    ws = shared.MiniWs("127.0.0.1", port, f"/ws/sessions/{session}?token={token}")
    ws.send_json({"type": "side_chat_start", "payload": {
        "session_id": session, "request_id": case, "question": "CASE:" + case, "history": []}})
    frames = []
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        frame = ws.recv_json(1)
        if frame:
            frames.append((frame["type"], frame["payload"]))
            if frame["type"] in ("side_chat_done", "side_chat_error"):
                break
    ws.close()
    results[case] = frames


def retries(frames):
    return [payload["retry"] for kind, payload in frames if kind == "side_chat_reset" and "retry" in payload]


def run_checks(url, port, token, log_dir):
    _, created = http("POST", url + "/api/sessions", {"permission_mode": "yolo", "model": "main"}, token=token)
    session = created["session_id"]
    shared.send(url, token, session, "hello")
    shared.wait_idle(url, token, session)
    results = {}
    cases = ["normal", "http503", "http429", "cut", "empty_once", "empty_always", "preamble_once", "preamble_always"]
    threads = [threading.Thread(target=ask, args=(port, token, session, case, results)) for case in cases]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()

    def last(case):
        return results[case][-1] if results.get(case) else ("", {})

    check("normal: answered without retry notices",
          last("normal")[1].get("answer") == "answer:normal" and not retries(results["normal"]), results["normal"])
    for case, reason in [("http503", "unavailable"), ("http429", "rate_limited"), ("cut", "unavailable")]:
        notices = retries(results[case])
        check(f"{case}: each retry reports its reason, attempt and wait",
              [(item["reason"], item["waiting"], item["attempt"]) for item in notices]
              == [(reason, True, 1), (reason, False, 1), (reason, True, 2), (reason, False, 2)]
              and all(item["delay_ms"] > 0 for item in notices if item["waiting"]), notices)
        check(f"{case}: the answer arrives after the service recovers",
              last(case)[1].get("answer") == "answer:" + case, last(case))
    check("empty once: retried and answered",
          last("empty_once")[1].get("answer") == "answer:empty_once"
          and [item["reason"] for item in retries(results["empty_once"])] == ["empty_reply"], results["empty_once"])
    check("empty always: stops after two retries with its own code",
          last("empty_always")[1].get("code") == "SIDE_CHAT_EMPTY_RESPONSE" and CALLS["empty_always"] == 3,
          (last("empty_always"), CALLS))
    check("preamble then empty: retried and answered",
          last("preamble_once")[1].get("answer") == "let me look\n\nanswer:preamble_once", results["preamble_once"])
    check("preamble then always empty: not reported as answered",
          last("preamble_always")[0] == "side_chat_error"
          and last("preamble_always")[1].get("code") == "SIDE_CHAT_EMPTY_RESPONSE", results["preamble_always"])
    log = "".join(path.read_text("utf-8", "replace") for path in log_dir.glob("daemon*.log"))
    failed = [line for line in log.splitlines() if "[side-chat] request failed" in line]
    check("log: one line per failed request, none for answered ones",
          len(failed) == 2 and all("code=SIDE_CHAT_EMPTY_RESPONSE" in line for line in failed), failed)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    binary = parser.parse_args().binary.resolve()
    with tempfile.TemporaryDirectory(prefix="ace-side-", ignore_cleanup_errors=True) as temporary:
        root = Path(temporary).resolve()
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
        (workspace / "README.md").write_text("demo", encoding="utf-8")
        fake = ThreadingHTTPServer(("127.0.0.1", 0), FakeModel)
        fake.daemon_threads = True
        threading.Thread(target=fake.serve_forever, daemon=True).start()
        config = {"saved_models": [{"name": "main", "provider": "openai", "api_key": "fixture", "model": "main-model",
                                    "base_url": "http://127.0.0.1:%d/v1" % fake.server_address[1]}],
                  "default_model_name": "main", "sandbox": {"enabled": False},
                  "migrations": {"disable_sandbox_once": True}, "network": {"proxy_mode": "off"}}
        (profile / ".acecode" / "config.json").write_text(json.dumps(config, indent=2), encoding="utf-8")
        env = {**os.environ, "HOME": str(profile), "USERPROFILE": str(profile),
               "APPDATA": str(profile / "AppData"), "LOCALAPPDATA": str(profile / "AppData"),
               "NO_PROXY": "127.0.0.1,localhost", "HTTP_PROXY": "", "HTTPS_PROXY": "", "ALL_PROXY": ""}
        port = shared.free_port()
        url = f"http://127.0.0.1:{port}"
        token = "side-accept-fixture"
        with (root / "daemon.log").open("wb") as log:
            daemon = subprocess.Popen([str(staged), "daemon", "--foreground", f"--port={port}", f"--token={token}",
                                       f"--cwd={workspace}", f"--run-dir={root / 'run'}"], cwd=workspace, env=env,
                                      stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
            try:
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
                run_checks(url, port, token, profile / ".acecode" / "logs")
            finally:
                if daemon.poll() is None:
                    daemon.terminate()
                    try:
                        daemon.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        daemon.kill()
                fake.shutdown()
    failures = [name for name, passed in shared.RESULTS if not passed]
    print(f"{len(shared.RESULTS) - len(failures)}/{len(shared.RESULTS)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
