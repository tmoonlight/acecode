"""重新生成 website_new 里由脚本产出的素材。

    python tools/build_assets.py fonts            按 index.html 的标题用字裁剪标题字体
    python tools/build_assets.py mask             从 hero.webp 提取火焰遮罩
    python tools/build_assets.py images <目录>    把原始 PNG 转成 WebP（目录里的文件名见 IMAGES）

依赖 Pillow、numpy、fontTools、brotli。标题字体取自思源黑体的可变字体（SIL OFL），
默认读 Windows 自带的 NotoSansSC-VF.ttf，可用 --font 指向别处。
"""
import argparse
import pathlib
import sys
from html.parser import HTMLParser

ROOT = pathlib.Path(__file__).resolve().parent.parent
MEDIA = ROOT / "assets" / "media"
FONTS = ROOT / "assets" / "fonts"
DEFAULT_FONT = pathlib.Path(r"C:\Windows\Fonts\NotoSansSC-VF.ttf")

# 原始文件名 -> (输出名, 最大宽度, WebP 质量)
IMAGES = {
    "engine-single-0.png": ("hero.webp", 1672, 92),
    "nozzle-macro-0.png": ("engine.webp", 1672, 82),
    "wing-vapor-0.png": ("wing.webp", 1672, 82),
    "cockpit-0.png": ("cockpit.webp", 1672, 82),
    "pin-0.png": ("pin.webp", 1672, 82),
    "takeoff-0.png": ("takeoff.webp", 1672, 82),
    "acecode-desktop-zh.png": ("desktop.webp", 1800, 90),
    "acecode-tui.png": ("tui.webp", 1708, 90),
}

# 脚本会改写的文字（版本号、包大小、各系统的按钮文案）也要在字体里。
EXTRA_TEXT = "0123456789.MBGKmbgk 约个种版 WindowsmacOSLinux下载前往页 ACECode"


class DisplayText(HTMLParser):
    """收集 h1、h2 和带 display 类的元素里的文字。"""

    def __init__(self):
        super().__init__()
        self.depth = 0
        self.text = []

    def handle_starttag(self, tag, attrs):
        classes = dict(attrs).get("class", "") or ""
        if self.depth or tag in ("h1", "h2") or "display" in classes.split():
            if tag not in ("br", "img", "input", "meta", "link"):
                self.depth += 1

    def handle_endtag(self, tag):
        if self.depth and tag not in ("br", "img", "input", "meta", "link"):
            self.depth -= 1

    def handle_data(self, data):
        if self.depth:
            self.text.append(data)


def build_fonts(font_path):
    from fontTools import subset
    from fontTools.ttLib import TTFont
    from fontTools.varLib import instancer

    parser = DisplayText()
    parser.feed((ROOT / "index.html").read_text(encoding="utf-8"))
    chars = sorted(set("".join(parser.text) + EXTRA_TEXT) - set("\r\n\t"))
    print(f"标题用字 {len(chars)} 个:", "".join(chars))

    font = TTFont(str(font_path))
    font = instancer.instantiateVariableFont(font, {"wght": 900})
    options = subset.Options()
    options.flavor = "woff2"
    options.layout_features = ["kern", "liga", "locl"]
    options.name_IDs = [0, 1, 2, 13, 14]
    options.notdef_outline = True
    subsetter = subset.Subsetter(options)
    subsetter.populate(text="".join(chars))
    subsetter.subset(font)
    FONTS.mkdir(parents=True, exist_ok=True)
    out = FONTS / "ace-display.woff2"
    font.flavor = "woff2"
    font.save(str(out))
    print(f"{out.name}: {out.stat().st_size / 1024:.1f} KB")


def build_images(src):
    from PIL import Image

    MEDIA.mkdir(parents=True, exist_ok=True)
    for name, (out_name, max_width, quality) in IMAGES.items():
        path = src / name
        if not path.exists():
            print("缺少", path)
            continue
        image = Image.open(path).convert("RGB")
        if image.width > max_width:
            image = image.resize((max_width, round(image.height * max_width / image.width)), Image.LANCZOS)
        out = MEDIA / out_name
        image.save(out, "WEBP", quality=quality, method=6)
        print(f"{out_name}: {image.width}x{image.height}, {out.stat().st_size / 1024:.0f} KB")


def build_mask():
    """火焰和尾流偏紫（红、蓝都高于绿），天空偏青蓝，金属偏暖：用「紫度」把火焰单独分出来。"""
    import numpy as np
    from PIL import Image, ImageFilter

    image = Image.open(MEDIA / "hero.webp").convert("RGB")
    rgb = np.asarray(image).astype(np.float32)
    height, width = rgb.shape[:2]
    red, green, blue = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    violet = np.minimum(red - green, blue - green)
    mask = np.clip((violet - 4.0) / 26.0, 0.0, 1.0)
    ys, xs = np.mgrid[0:height, 0:width]
    u, v = xs / width, ys / height
    # 喷口深处的火焰是亮蓝色（红低于绿），按亮度补进来，范围限制在喷口内圈。
    inner = np.clip(1.0 - ((u - 0.690) / 0.066) ** 2 - ((v - 0.487) / 0.150) ** 2, 0.0, 1.0)
    mask = np.maximum(mask, np.clip((blue - 120.0) / 50.0, 0.0, 1.0) * np.clip(inner * 3.0, 0.0, 1.0))
    # 只留喷口和尾流所在的那一块，别处的紫色反光（跑道、起落架）不算。
    box = (np.clip((u - 0.27) / 0.08, 0, 1) * np.clip((0.775 - u) / 0.02, 0, 1)
           * np.clip((v - 0.27) / 0.06, 0, 1) * np.clip((0.70 - v) / 0.06, 0, 1))
    mask *= box
    picture = Image.fromarray((mask * 255).astype(np.uint8))
    picture = picture.filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.GaussianBlur(14))
    picture = picture.resize((width // 3, height // 3), Image.LANCZOS)
    out = MEDIA / "hero-flame-mask.png"
    picture.save(out, optimize=True)
    print(f"{out.name}: {picture.width}x{picture.height}, {out.stat().st_size / 1024:.1f} KB")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("step", choices=["fonts", "mask", "images"])
    parser.add_argument("src", nargs="?", type=pathlib.Path)
    parser.add_argument("--font", type=pathlib.Path, default=DEFAULT_FONT)
    args = parser.parse_args()
    if args.step == "fonts":
        build_fonts(args.font)
    elif args.step == "mask":
        build_mask()
    else:
        if not args.src:
            sys.exit("images 需要给出原始 PNG 所在的目录")
        build_images(args.src)


if __name__ == "__main__":
    main()
