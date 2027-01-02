"""Exercise Chromium header preparation without fetching the fork."""
from pathlib import Path
import subprocess
import tempfile
import unittest

PATCH = Path(__file__).resolve().parents[2] / "cmake/acecode_webview_chromium_patch.cmake"
X11 = Path("webview/detail/platform/linux/chromium/x11.hh")
GRAB = """    // Lets us know about clicks before the browser does.
    xcb_grab_button(x11.get(), 0, m_window, XCB_EVENT_MASK_BUTTON_PRESS,
                    XCB_GRAB_MODE_SYNC, XCB_GRAB_MODE_ASYNC, XCB_WINDOW_NONE,
                    XCB_CURSOR_NONE, XCB_BUTTON_INDEX_ANY, XCB_MOD_MASK_ANY);
"""


class ChromiumHeadersTest(unittest.TestCase):
    def test_private_headers(self):
        with tempfile.TemporaryDirectory(prefix="webview test ") as directory:
            root = Path(directory)
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.20)\n'
                'project(headers NONE)\n'
                f'include("{PATCH.as_posix()}")\n'
                'acecode_prepare_chromium_headers("${CMAKE_SOURCE_DIR}/src" "${CMAKE_BINARY_DIR}/include")\n'
            )
            source = root / "src" / X11
            source.parent.mkdir(parents=True)
            source.write_text(GRAB)
            source.chmod(0o444)
            peer = source.with_name("view.hh")
            peer.write_text('#include "x11.hh"\n')

            def configure(build, check=True):
                result = subprocess.run(["cmake", "-S", root, "-B", root / build],
                                        capture_output=True, text=True)
                if check:
                    self.assertEqual(result.returncode, 0, result.stderr)
                return result

            configure("first")
            output = root / "first/include" / X11
            fixed = output.read_text()
            self.assertNotIn("XCB_BUTTON_INDEX_ANY", fixed)
            self.assertIn("button = XCB_BUTTON_INDEX_1", fixed)
            self.assertIn("button <= XCB_BUTTON_INDEX_3", fixed)
            self.assertEqual(output.with_name("view.hh").read_bytes(), peer.read_bytes())
            timestamp = output.stat().st_mtime_ns
            configure("first")
            configure("second")
            self.assertEqual(output.stat().st_mtime_ns, timestamp)
            self.assertEqual((root / "second/include" / X11).read_text(), fixed)
            self.assertEqual(source.read_text(), GRAB)

            source.chmod(0o644)
            source.write_text(fixed)
            configure("first")
            self.assertEqual(output.read_text(), fixed)
            source.write_text("// unrelated: button <= XCB_BUTTON_INDEX_3\n")
            failure = configure("first", check=False)
            self.assertNotEqual(failure.returncode, 0)
            self.assertIn("x11.hh changed", failure.stderr)


if __name__ == "__main__":
    unittest.main()
