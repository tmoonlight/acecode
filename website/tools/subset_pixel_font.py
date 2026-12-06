"""把寒蝉点阵体(ChillBitmap 16px)裁成官网用到的字形。

用法:python subset_pixel_font.py <下载页 fonts 目录> <输出目录>
下载页的字体按 Unicode 区段分片;这里只取首屏点阵标题和大号数字用到的字,
输出两份 woff2(拉丁 + 中文),页面按 unicode-range 分别加载。
需要 fonttools 和 brotli:pip install fonttools brotli
"""
import sys
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont

# 点阵标题、数字展示和预留的几个常用字。改页面里的点阵文字时同步改这里。
CJK_TEXT = "极致轻量、功能全面的通用下载装解压即用个平台内核一轻全"
LATIN_TEXT = "".join(chr(c) for c in range(0x20, 0x7F))


def subset_one(src: Path, text: str, dst: Path) -> None:
    font = TTFont(src)
    options = subset.Options()
    options.flavor = "woff2"
    options.layout_features = []
    options.name_IDs = ["*"]
    options.notdef_outline = True
    sub = subset.Subsetter(options)
    sub.populate(text=text)
    sub.subset(font)
    font.flavor = "woff2"
    font.save(dst)
    cmap = font.getBestCmap()
    missing = [ch for ch in text if ord(ch) not in cmap]
    print(f"{dst.name}: {dst.stat().st_size} bytes, missing={missing}")


def main() -> None:
    src_dir = Path(sys.argv[1])
    out_dir = Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)
    subset_one(src_dir / "chill-16-base.woff2", LATIN_TEXT, out_dir / "ace-pixel-latin.woff2")
    subset_one(src_dir / "chill-16-cjk-1.woff2", CJK_TEXT, out_dir / "ace-pixel-cjk.woff2")


if __name__ == "__main__":
    main()
