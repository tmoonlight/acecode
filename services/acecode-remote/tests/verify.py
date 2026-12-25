"""Exercise a published remote service against disposable storage and synthetic inputs."""
import argparse
import base64
import hashlib
import http.client
import http.cookiejar
import io
import json
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import urllib.error
import urllib.request
import uuid
import zipfile


def archive(path, data, extra=None):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as output:
        output.writestr(path, data)
        for name, content in (extra or {}).items():
            output.writestr(name, content)
    return buffer.getvalue()


def multipart(filename, data, field=None):
    boundary = uuid.uuid4().hex
    body = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{filename}"'
            '\r\nContent-Type: application/zip\r\n\r\n').encode() + data + b"\r\n"
    if field is not None:
        body += (f'--{boundary}\r\nContent-Disposition: form-data; name="filename"\r\n\r\n'
                 f'{field}\r\n').encode()
    return body + f'--{boundary}--\r\n'.encode(), {"Content-Type": "multipart/form-data; boundary=" + boundary}


class Client:
    def __init__(self, base):
        self.base = base
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                                   urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))

    def request(self, path, status=200, body=None, headers=None):
        req = urllib.request.Request(self.base + path, body, headers or {})
        try:
            res = self.opener.open(req, timeout=20)
        except urllib.error.HTTPError as exc:
            res = exc
        with res:
            data = res.read()
            assert res.status == status, (path, res.status, status, data[:200])
            return data

    def get(self, path):
        return json.loads(self.request(path))

    def post(self, path, payload, status=200, origin=None):
        data, headers = payload
        headers.update({"Origin": origin or self.base, "X-Workshop-Request": "1"})
        return json.loads(self.request("/workshop/api/" + path, status, data, headers))


def public_catalogs(client):
    assert b"workshop.js" in client.request("/workshop/")
    for path in ("workshop.js", "workshop.css", "assets/acecode-logo.png", "admin"):
        assert client.request("/workshop/" + path)
    assert client.get("/workshop/health")["requires_approval"]
    for path in ("admin-key.txt", "data/admin.json", "api/admin/plugins"):
        client.request("/workshop/" + path, 401 if path.startswith("api/") else 404)
    for kind in ("plugins", "themes"):
        path = "/workshop/api/" + kind
        catalog = client.get(path)
        assert catalog["requires_approval"] and catalog["total"] > 0
        entries = list(catalog[kind])
        page = 1
        while len(entries) < catalog["total"]:
            page += 1
            more = client.get(f"{path}?page={page}")[kind]
            assert more and kind == "themes"
            entries.extend(more)
        assert len(entries) == catalog["total"]
        for entry in entries:
            assert entry["status"] == "approved"
            assert entry["download_url"] == f'{path}/{entry["key"]}/download'
            data = client.request(entry["download_url"])
            assert len(data) == entry["bytes"] and hashlib.sha256(data).hexdigest() == entry["key"] == entry["sha256"]
            if kind == "themes":
                assert client.request(entry["thumbnail_url"]).startswith(b"\x89PNG")
            elif "icon_url" in entry:
                assert entry["icon_url"] == f'{path}/{entry["key"]}/icon'
                assert 0 < len(client.request(entry["icon_url"])) <= 1024 * 1024
        print(kind, len(entries), "verified")
    for name in ("catalog.json", "catalog-v2.json"):
        entries = client.get("/themes/" + name)["themes"]
        assert entries
        for theme in entries:
            for resource in ("thumbnail", "package"):
                asset = theme[resource]
                data = client.request("/themes/" + asset["path"])
                assert len(data) == asset["bytes"] and hashlib.sha256(data).hexdigest() == asset["sha256"]
        print(name, len(entries), "verified")


PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==")


def seed_legacy_plugin(data_dir):
    manifest = {"name": "legacy-fixture", "version": "1.0.0"}
    data = archive(".acecode-plugin/plugin.json", json.dumps(manifest), {"icon.png": PNG})
    key = hashlib.sha256(data).hexdigest()
    folder = data_dir / "plugins" / key
    folder.mkdir(parents=True)
    (folder / "plugin.zip").write_bytes(data)
    record = dict(manifest, key=key, sha256=key, bytes=len(data), status="pending",
                  display_name=manifest["name"], imported_at="2026-01-01T00:00:00Z")
    (folder / "record.json").write_text(json.dumps(record))
    return key


def moderation(client, data_dir, legacy_key):
    manifest = json.dumps({"name": "remote-fixture", "version": "1.0.0", "description": "test"})
    data = archive("plugin/.acecode-plugin/plugin.json", manifest, {"plugin/icon.png": PNG})
    key = hashlib.sha256(data).hexdigest()
    payload = multipart("test.zip", data)
    client.post("plugins", payload, 403, origin="https://other.invalid")
    assert client.post("plugins/preview", payload)["plugin"]["key"] == key
    assert client.post("plugins", payload, 201)["status"] == "pending"
    download = f"/workshop/api/plugins/{key}/download"
    icon = f"/workshop/api/plugins/{key}/icon"
    legacy_icon = f"/workshop/api/plugins/{legacy_key}/icon"
    client.request(download, 404)
    client.request(icon, 404)
    client.request(legacy_icon, 404)
    visitor = Client(client.base)
    assert key not in visitor.request("/workshop/api/plugins").decode()
    credentials = {"key": (data_dir / "admin-key.txt").read_text().strip()}
    client.post("admin/session", (json.dumps(credentials).encode(), {"Content-Type": "application/json"}))
    assert client.get("/workshop/api/admin/session")["authenticated"]
    assert client.request(download) == data
    assert client.request(legacy_icon) == PNG
    assert client.request(icon) == PNG
    client.post(f"admin/plugins/{key}/approve", (b"", {}))
    assert visitor.request(download) == data
    entry = next(p for p in visitor.get("/workshop/api/plugins")["plugins"] if p["key"] == key)
    assert entry["icon_url"] == icon
    with visitor.opener.open(visitor.base + icon) as response:
        assert response.headers["Content-Type"] == "image/png"
        assert response.headers["X-Content-Type-Options"] == "nosniff"
        assert response.read() == PNG
    client.post(f"admin/plugins/{key}/reject", (b"", {}))
    visitor.request(download, 404)
    visitor.request(icon, 404)
    for name, image in (("svg", b"<svg/>"), ("large", PNG + bytes(1024 * 1024)), ("empty", b"")):
        manifest = json.dumps({"name": f"bad-icon-{name}", "version": "1.0.0"})
        package = archive(".acecode-plugin/plugin.json", manifest, {"icon.png": image})
        client.post("plugins", multipart("bad-icon.zip", package), 201)
        bad_key = hashlib.sha256(package).hexdigest()
        result = client.post(f"admin/plugins/{bad_key}/approve", (b"", {}))
        assert "icon_url" not in result["plugin"]
        visitor.request(f"/workshop/api/plugins/{bad_key}/icon", 404)
    print("moderation, origin and private access verified")


def feedback(client, data_dir, port):
    path = "/feedback/"
    name = "acecode_feedback_desktop_20261213_000000_windows_x64.zip"
    data = archive("feedback.json", '{"synthetic":true}')

    def send(filename=name, field=name, content=data, status=201, agent="acecode-feedback"):
        body, headers = multipart(filename, content, field)
        headers["User-Agent"] = agent
        result = json.loads(client.request(path, status, body, headers))
        assert result["success"] == (status == 201)
        return result

    first = send()
    assert first["size"] == len(data)
    assert send()["filename"] != first["filename"]
    legacy = "acecode-feedback-desktop-20260901.zip"
    send(legacy, legacy)
    directory = data_dir / "feedback"
    assert (directory / first["filename"]).read_bytes() == data
    client.request(path, 405)
    for prefix in (path, "/themes/", "/workshop/", "/workshop/feedback/"):
        client.request(prefix + first["filename"], 404)
    send(agent="browser", status=403)
    send(field=legacy, status=400)
    send(field=None, status=400)
    send("../" + name, "../" + name, status=400)
    send(content=b"PK\x03\x04" + bytes(256), status=400)
    send(content=data[:-4], status=400)
    client.request(path, 415, b"{}", {"User-Agent": "acecode-feedback", "Content-Type": "application/json"})
    # The request limit is checked before receiving any body bytes.
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    conn.request("POST", path, headers={"User-Agent": "acecode-feedback",
                                      "Content-Length": str(65 * 1024 * 1024),
                                      "Content-Type": "multipart/form-data; boundary=test"})
    assert conn.getresponse().status == 413
    conn.close()
    # Also exercise the independent file limit inside the multipart overhead allowance.
    send(content=bytes(64 * 1024 * 1024 + 1), status=413)
    assert len(list(directory.iterdir())) == 3 and not list(directory.glob("*.part"))
    for _ in range(21):
        try:
            client.opener.open(client.base + path, b"", timeout=5)
        except urllib.error.HTTPError as exc:
            if exc.code == 429:
                break
            assert exc.code == 403
    else:
        raise AssertionError("Missing rate limit")
    print("feedback acceptance, collision, privacy, invalid input and size limits verified")


def run_local(publish):
    with tempfile.TemporaryDirectory() as temp:
        data_dir = Path(temp) / "data"
        legacy_key = seed_legacy_plugin(data_dir)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        client = Client(f"http://127.0.0.1:{port}")
        process = subprocess.Popen(["dotnet", str(publish / "Acecode.Remote.dll"),
                                    "--urls", client.base, "--Workshop:DataRoot", str(data_dir)])
        try:
            for _ in range(200):
                if process.poll() is not None:
                    raise RuntimeError("Service exited during startup")
                try:
                    client.get("/workshop/health")
                    break
                except urllib.error.URLError:
                    time.sleep(0.1)
            public_catalogs(client)
            moderation(client, data_dir, legacy_key)
            feedback(client, data_dir, port)
        finally:
            process.terminate()
            process.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    args = parser.add_mutually_exclusive_group(required=True)
    args.add_argument("--publish", type=Path)
    args.add_argument("--public", help="Read-only verification of public assets and package hashes")
    options = parser.parse_args()
    if options.public:
        public_catalogs(Client(options.public.rstrip("/")))
    else:
        run_local(options.publish.resolve())
