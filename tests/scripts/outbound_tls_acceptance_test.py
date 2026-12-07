#!/usr/bin/env python3
"""出站 HTTPS 不校验服务器证书的真实程序验收(openspec permissive-outbound-tls)。

用法:
    python -I tests/scripts/outbound_tls_acceptance_test.py --binary <acecode 可执行文件>

做法:用 openssl 现场生成一张自签名证书(主机名写成别的名字),在本机起一个只有这张证书
的假 OpenAI 兼容 HTTPS 服务;再用隔离的用户目录跑一次 headless(`acecode -p`),模型地址
指向这个服务。核对:
  1. 对照:会校验证书的客户端(Python 默认设置)连这个服务被证书错误拒绝;
  2. ACECode 的模型请求到达了服务,进程正常退出,结果里是服务返回的那句话。

用哪种 TLS 后端取决于被测程序:Windows 版是 Schannel,macOS / Linux 版是 OpenSSL。
在 macOS / Linux 上跑这个脚本,就是在验证内网里报 "unable to get local issuer
certificate" 的那条路径。需要 PATH 里有 openssl 命令;没有时以退出码 2 跳过。
"""
import argparse
import json
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REPLY = "tls-acceptance-ok"
REQUESTS = []
LOCK = threading.Lock()
RESULTS = []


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

    def do_GET(self):
        self._send_json(200, {"data": [{"id": "main-model"}]})

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length) or b"{}")
        with LOCK:
            REQUESTS.append(self.path)
        model = body.get("model", "")
        usage = {"prompt_tokens": 10, "completion_tokens": 5, "total_tokens": 15}
        if not body.get("stream"):
            return self._send_json(200, {"id": "c", "object": "chat.completion", "model": model, "choices": [{
                "index": 0, "finish_reason": "stop", "message": {"role": "assistant", "content": REPLY}}],
                "usage": usage})
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Connection", "close")
        self.end_headers()
        chunks = [
            {"id": "c", "object": "chat.completion.chunk", "model": model,
             "choices": [{"index": 0, "delta": {"role": "assistant", "content": REPLY}, "finish_reason": None}]},
            {"id": "c", "object": "chat.completion.chunk", "model": model,
             "choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}], "usage": usage},
        ]
        for chunk in chunks:
            self.wfile.write(("data: " + json.dumps(chunk) + "\n\n").encode("utf-8"))
        self.wfile.write(b"data: [DONE]\n\n")
        self.wfile.flush()
        self.close_connection = True


def check(name, condition, detail=""):
    RESULTS.append(bool(condition))
    print(("PASS " if condition else "FAIL ") + name + ("" if condition else f"  -- {detail}"))


def make_certificate(directory):
    """自签名、主机名不符的证书:校验证书链或核对主机名的客户端都会拒绝它。"""
    key, cert = directory / "key.pem", directory / "cert.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
                    "-keyout", str(key), "-out", str(cert), "-subj", "/CN=not-this-host.invalid"],
                   check=True, capture_output=True)
    return key, cert


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--timeout", type=int, default=120, help="seconds to wait for the headless run")
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not shutil.which("openssl"):
        print("SKIP openssl command not found")
        return 2

    # 短的真实路径,避开目录联接与 MAX_PATH。
    temp_base = binary.anchor if os.name == "nt" else None
    with tempfile.TemporaryDirectory(prefix="ace-tls-", dir=temp_base) as temporary:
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

        key, cert = make_certificate(root)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certfile=str(cert), keyfile=str(key))
        server = ThreadingHTTPServer(("127.0.0.1", 0), FakeModel)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        port = server.server_address[1]
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = f"https://127.0.0.1:{port}"

        try:
            rejected = False
            try:
                urllib.request.urlopen(base + "/v1/models", timeout=10)
            except urllib.error.URLError as error:
                rejected = isinstance(error.reason, ssl.SSLError)
            check("control: a verifying client rejects this certificate", rejected)

            config = {"saved_models": [{"name": "main", "provider": "openai", "base_url": base + "/v1",
                                        "api_key": "fixture", "model": "main-model"}],
                      "default_model_name": "main", "network": {"proxy_mode": "off"}}
            (profile / ".acecode" / "config.json").write_text(json.dumps(config, indent=2), encoding="utf-8")
            env = {**os.environ, "HOME": str(profile), "USERPROFILE": str(profile),
                   "APPDATA": str(profile / "AppData"), "LOCALAPPDATA": str(profile / "AppData"),
                   "NO_PROXY": "127.0.0.1,localhost", "HTTP_PROXY": "", "HTTPS_PROXY": "", "ALL_PROXY": ""}
            command = [str(staged), "-p", "Say hello.", "--model", "main", "--output-format", "json"]
            try:
                done = subprocess.run(command, cwd=workspace, env=env, capture_output=True,
                                      stdin=subprocess.DEVNULL, timeout=args.timeout)
                output = done.stdout.decode("utf-8", "replace")
                tail = output[-600:] + done.stderr.decode("utf-8", "replace")[-600:]
                check("headless run exits cleanly", done.returncode == 0, tail)
            except subprocess.TimeoutExpired as expired:
                # 校验证书的旧版本连不上这个服务,会一直重试到超时。
                output = (expired.stdout or b"").decode("utf-8", "replace")
                tail = output[-600:] + (expired.stderr or b"").decode("utf-8", "replace")[-600:]
                check("headless run exits cleanly", False, f"no result after {args.timeout}s; {tail}")
            with LOCK:
                posted = list(REQUESTS)
            check("the model request reached the self-signed server",
                  any(path.endswith("/chat/completions") for path in posted), posted)
            result = {}
            for line in reversed(output.strip().splitlines()):
                try:
                    result = json.loads(line)
                    break
                except ValueError:
                    continue
            check("the reply is the one the server sent",
                  result.get("is_error") is False and REPLY in str(result.get("result", "")), tail)
        finally:
            server.shutdown()

    print(f"{sum(RESULTS)}/{len(RESULTS)} checks passed")
    return 0 if all(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
