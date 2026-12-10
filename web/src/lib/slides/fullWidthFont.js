// 一份只有字宽、没有字形的字体:中日韩文字一律一个字宽,英文按常见无衬线体的宽度。
//
// daemon 那台机器可能一个中文字体都没有(精简的 Linux、安卓版带的小系统)。那时引擎不知道中文多宽,
// 会把字叠在一起。排在所有真字体之后兜底;画字仍由浏览器挑它自己有的字体。

// U+0020 到 U+007E。
const ASCII_WIDTHS = Object.freeze([
  278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556,
  556, 556, 278, 278, 584, 584, 584, 556, 1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778,
  667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556, 333, 556, 556, 500, 556, 556, 278, 556,
  556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584,
]);
const OTHER_WIDTH = 556;
// 窄字排在前面:字宽表可以只写到第一个全角字形,后面的沿用同一个宽度。
const NARROW_RANGES = Object.freeze([[0x20, 0x7e], [0xa0, 0x2e7f]]);
const WIDE_RANGES = Object.freeze([
  [0x2e80, 0xa4cf], // 部首、标点、假名、汉字、彝文
  [0xac00, 0xd7a3], // 韩文
  [0xf900, 0xfaff],
  [0xfe30, 0xfe4f],
  [0xff01, 0xff60],
  [0xffe0, 0xffe6],
]);
const RANGES = Object.freeze([...NARROW_RANGES, ...WIDE_RANGES]);
const count = (ranges) => ranges.reduce((sum, [from, to]) => sum + to - from + 1, 0);
const UNITS = 1000;
const ASCENT = 880;
const DESCENT = 120;

export const FULL_WIDTH_FAMILY = 'ACE Full Width';

function table(size, write) {
  const bytes = new Uint8Array(size);
  write(new DataView(bytes.buffer), bytes);
  return bytes;
}

function buildFont() {
  const glyphs = 1 + count(RANGES);
  const metrics = 1 + count(NARROW_RANGES) + 1;
  const tables = {
    'OS/2': table(96, (v) => {
      v.setUint16(0, 4);
      v.setInt16(2, UNITS);
      v.setUint16(4, 400);
      v.setUint16(6, 5);
      v.setUint16(64, RANGES[0][0]);
      v.setUint16(66, RANGES.at(-1)[1]);
      v.setInt16(68, ASCENT);
      v.setInt16(70, -DESCENT);
      v.setUint16(74, ASCENT);
      v.setUint16(76, DESCENT);
    }),
    cmap: table(12 + 16 + RANGES.length * 12, (v) => {
      v.setUint16(2, 1);
      v.setUint16(4, 3); // Windows,完整 Unicode
      v.setUint16(6, 10);
      v.setUint32(8, 12);
      v.setUint16(12, 12);
      v.setUint32(16, 16 + RANGES.length * 12);
      v.setUint32(24, RANGES.length);
      let glyph = 1;
      RANGES.forEach(([from, to], i) => {
        v.setUint32(28 + i * 12, from);
        v.setUint32(32 + i * 12, to);
        v.setUint32(36 + i * 12, glyph);
        glyph += to - from + 1;
      });
    }),
    head: table(54, (v) => {
      v.setUint32(0, 0x00010000);
      v.setUint32(12, 0x5f0f3cf5);
      v.setUint16(18, UNITS);
      v.setInt16(38, -DESCENT);
      v.setInt16(40, UNITS);
      v.setInt16(42, ASCENT);
    }),
    hhea: table(36, (v) => {
      v.setUint32(0, 0x00010000);
      v.setInt16(4, ASCENT);
      v.setInt16(6, -DESCENT);
      v.setUint16(10, UNITS);
      v.setUint16(34, metrics);
    }),
    hmtx: table(metrics * 4 + (glyphs - metrics) * 2, (v) => {
      for (let glyph = 0; glyph < metrics; glyph += 1) {
        v.setUint16(glyph * 4, glyph === metrics - 1 ? UNITS : ASCII_WIDTHS[glyph - 1] ?? OTHER_WIDTH);
      }
    }),
    maxp: table(6, (v) => {
      v.setUint32(0, 0x00005000);
      v.setUint16(4, glyphs);
    }),
    name: table(6, (v) => v.setUint16(4, 6)),
    post: table(32, (v) => v.setUint32(0, 0x00030000)),
  };
  const entries = Object.entries(tables);
  const header = 12 + entries.length * 16;
  const padded = (size) => Math.ceil(size / 4) * 4;
  const total = entries.reduce((sum, [, bytes]) => sum + padded(bytes.length), header);
  return table(total, (view, out) => {
    view.setUint32(0, 0x00010000);
    view.setUint16(4, entries.length);
    view.setUint16(6, 128);
    view.setUint16(8, 3);
    let offset = header;
    entries.forEach(([tag, bytes], i) => {
      const at = 12 + i * 16;
      for (let c = 0; c < 4; c += 1) out[at + c] = tag.charCodeAt(c);
      view.setUint32(at + 8, offset);
      view.setUint32(at + 12, bytes.length);
      out.set(bytes, offset);
      offset += padded(bytes.length);
    });
  });
}

let cached = null;
export function fullWidthFont() {
  cached ??= buildFont();
  return cached;
}
