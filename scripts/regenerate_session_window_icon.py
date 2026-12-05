"""Regenerate the Windows icon of the detached session panel window.

Source: ``assets/branding/acecode-session-icon.svg`` (the brand tile with the
sidebar's chat-bubble session glyph). Output: ``assets/windows/acecode_session.ico``,
embedded as icon resource 2 by ``assets/windows/acecode.rc.in``. Rasterizing
reuses ``regenerate_icons.rasterize_svg`` (sips / rsvg-convert / ImageMagick /
Playwright with Chromium).

Usage:
  python3 scripts/regenerate_session_window_icon.py [preview.png]
"""

import sys
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from regenerate_icons import ICO_SIZES, rasterize_svg  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "assets" / "branding" / "acecode-session-icon.svg"
WIN_ICO = ROOT / "assets" / "windows" / "acecode_session.ico"
# 20 / 40 are the small / large frame sizes at 125% and 250% display scaling.
SESSION_ICO_SIZES = sorted(set(ICO_SIZES) | {20, 40})


def main() -> int:
    master = rasterize_svg(SOURCE).convert("RGBA")
    frames = [master.resize((size, size), Image.Resampling.LANCZOS) for size in SESSION_ICO_SIZES]
    largest = frames[-1]
    largest.save(
        WIN_ICO,
        format="ICO",
        sizes=[(size, size) for size in SESSION_ICO_SIZES],
        append_images=frames[:-1],
    )
    print(f"wrote {WIN_ICO.relative_to(ROOT)} ({', '.join(str(s) for s in SESSION_ICO_SIZES)})")
    if len(sys.argv) > 1:
        preview = Image.new("RGBA", (sum(SESSION_ICO_SIZES) + 8 * len(SESSION_ICO_SIZES), 256), (0, 0, 0, 0))
        x = 0
        for frame in frames:
            preview.paste(frame, (x, 256 - frame.height), frame)
            x += frame.width + 8
        preview.save(sys.argv[1])
        print(f"preview {sys.argv[1]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
