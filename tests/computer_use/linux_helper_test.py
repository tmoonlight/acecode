#!/usr/bin/env python3
"""Exercise the Linux helper protocol/lifetime without capturing or injecting input."""
import json
import os
import selectors
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HELPER = str(Path(sys.argv.pop(1)).resolve())


def read_line(process, timeout=5):
    with selectors.DefaultSelector() as selector:
        selector.register(process.stdout, selectors.EVENT_READ)
        if not selector.select(timeout):
            raise AssertionError("helper response timed out")
    line = process.stdout.readline()
    if not line:
        raise AssertionError("helper closed without a response")
    return json.loads(line)


def send(process, request):
    process.stdin.write(json.dumps(request) + "\n")
    process.stdin.flush()
    return read_line(process)


class LinuxHelperProtocol(unittest.TestCase):
    def setUp(self):
        self.runtime = tempfile.TemporaryDirectory(prefix="acecode-cu-runtime-")
        self.env = os.environ.copy()
        self.env["XDG_RUNTIME_DIR"] = self.runtime.name
        self.env.pop("DISPLAY", None)
        self.env["DISPLAY"] = ":987654"
        self.env.pop("WAYLAND_DISPLAY", None)
        self.env.pop("XDG_SESSION_TYPE", None)

    def tearDown(self):
        self.runtime.cleanup()

    def worker(self, arguments=()):
        child = subprocess.Popen([HELPER, *arguments], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, text=True, env=self.env)

        def cleanup():
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)
            child.stdin.close()
            child.stdout.close()
            child.stderr.close()

        self.addCleanup(cleanup)
        return child

    def test_protocol_bounds_and_invalid_observation(self):
        child = self.worker()
        child.stdin.write("invalid json\n")
        child.stdin.flush()
        self.assertEqual(read_line(child)["error"], "invalid_json")
        self.assertEqual(send(child, {"protocol_version": 2})["error"], "protocol_mismatch")
        reply = send(child, {"protocol_version": 1, "action": "click", "window": 1,
                             "observation_id": "forged", "x": 1, "y": 1})
        self.assertEqual(reply["error"], "stale_observation")
        child.stdin.write("x" * (256 * 1024 + 1) + "\n")
        child.stdin.flush()
        self.assertEqual(read_line(child)["error"], "request_too_large")
        self.assertEqual(child.wait(timeout=3), 3)

    def test_exclusive_lease_released_after_shutdown(self):
        first = self.worker()
        self.assertTrue(send(first, {"protocol_version": 1, "action": "release"})["success"])
        second = self.worker()
        busy = send(second, {"protocol_version": 1, "action": "release"})
        self.assertEqual(busy["output"]["error"], "COMPUTER_USE_BUSY")
        second.wait(timeout=3)
        first.terminate()
        first.wait(timeout=3)
        third = self.worker()
        self.assertTrue(send(third, {"protocol_version": 1, "action": "release"})["success"])

    def test_lease_without_runtime_directory(self):
        # 触发场景:su / cron / 精简容器里没有 XDG_RUNTIME_DIR。
        # 期望行为:改用 /tmp 下本用户私有的目录,照样能用、照样互斥。
        # 回归:旧实现没有创建这个目录,每次都误报「被另一个 ACECode 占用」。
        self.env.pop("XDG_RUNTIME_DIR")
        self.env["DISPLAY"] = f":{900000 + os.getpid() % 90000}"
        first = self.worker()
        self.assertTrue(send(first, {"protocol_version": 1, "action": "release"})["success"])
        busy = send(self.worker(), {"protocol_version": 1, "action": "release"})
        self.assertEqual(busy["output"]["error"], "COMPUTER_USE_BUSY")

    def test_unusable_lease_directory_is_not_reported_as_busy(self):
        # 触发场景:XDG_RUNTIME_DIR 指向不存在的目录,租约文件建不出来。
        # 期望行为:报启动失败并指出原因;报「被占用」会让人白等一个不存在的会话。
        self.env["XDG_RUNTIME_DIR"] = os.path.join(self.runtime.name, "missing")
        reply = send(self.worker(), {"protocol_version": 1, "action": "release"})
        self.assertEqual(reply["output"]["error"], "COMPUTER_USE_START_ERROR")

    def test_parent_death_terminates_idle_worker_and_releases_lease(self):
        code = '''import subprocess, sys, json, os, tempfile
runtime = tempfile.mkdtemp(prefix="acecode-cu-parent-")
env = os.environ.copy()
env["XDG_RUNTIME_DIR"] = runtime
env["DISPLAY"] = ":987654"
env.pop("WAYLAND_DISPLAY", None)
env.pop("XDG_SESSION_TYPE", None)
p = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)
p.stdin.write('{"protocol_version":1,"action":"release"}\\n'); p.stdin.flush()
assert json.loads(p.stdout.readline())["success"]
print(p.pid, flush=True)
os._exit(0)
'''
        parent = subprocess.run([sys.executable, "-c", code, HELPER], capture_output=True, text=True, timeout=5)
        self.assertEqual(parent.returncode, 0, parent.stderr)
        pid = int(parent.stdout.strip())
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            result = subprocess.run(["ps", "-p", str(pid), "-o", "stat="], capture_output=True, text=True)
            if result.returncode != 0 or result.stdout.strip().startswith("Z"):
                break
            time.sleep(0.05)
        else:
            os.kill(pid, 9)
            self.fail("worker survived its parent")
        child = self.worker()
        self.assertTrue(send(child, {"protocol_version": 1, "action": "release"})["success"])

    def test_availability_probe_does_not_take_lease_and_is_noninteractive(self):
        child = self.worker()
        self.assertTrue(send(child, {"protocol_version": 1, "action": "release"})["success"])
        probe = subprocess.run([HELPER, "--availability"], capture_output=True, text=True,
                               timeout=8, env=self.env)
        self.assertEqual(probe.returncode, 0, probe.stderr)
        message = json.loads(probe.stdout)
        self.assertEqual(message["protocol_version"], 1)
        self.assertTrue(message["success"])
        output = message["output"]
        self.assertIn(output["display_server"], ["none", "x11"])
        self.assertIn(output["accessibility"], ["not_required"])
        self.assertIn(output["screen_recording"], ["not_required"])
        self.assertFalse(output["ready"])
        self.assertTrue(send(child, {"protocol_version": 1, "action": "release"})["success"])


if __name__ == "__main__":
    unittest.main()
