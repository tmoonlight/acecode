// 幻灯片用到的字体。
//
// 排版:daemon 从本机字体里取出字宽等数据(不含字形轮廓,一份中文字体约 0.2 MB)交给引擎。
// 画字:浏览器直接用系统里装好的同一份字体,用私有名登记,避免和页面自己的字体名混在一起;
//       系统里没装的(Office 下载的云字体)才把整份字体要过来。

import { FULL_WIDTH_FAMILY, fullWidthFont } from './fullWidthFont.js';

const SUBSTITUTE_FAMILIES = Object.freeze([
  'DengXian', 'Microsoft YaHei', 'PingFang SC', 'Hiragino Sans GB', 'Noto Sans CJK SC', 'Source Han Sans SC',
  'WenQuanYi Micro Hei', 'Arial', 'Helvetica', 'DejaVu Sans',
]);

const faceKey = (face) => `${face.family.toLowerCase()}|${face.bold ? 1 : 0}|${face.italic ? 1 : 0}`;

function bytesFromBase64(text) {
  const raw = atob(text);
  const out = new Uint8Array(raw.length);
  for (let i = 0; i < raw.length; i += 1) out[i] = raw.charCodeAt(i);
  return out;
}

// 整个页面共用:同一份字体只取一次。值是 Promise<{ bytes, css } | null>。
const loaded = new Map();
let sequence = 0;

const localSource = (name) => `local("${String(name).replace(/["\\]/g, '\\$&')}")`;

async function registerForPainting(api, face, info) {
  const css = `ace-slide-font-${sequence += 1}`;
  const descriptors = { weight: face.bold ? '700' : '400', style: face.italic ? 'italic' : 'normal' };
  const names = [info.full_name, info.postscript_name].filter(Boolean);
  const attempts = [];
  if (info.installed && names.length) {
    attempts.push(() => new FontFace(css, names.map(localSource).join(', '), descriptors).load());
  }
  attempts.push(async () => new FontFace(css, await api.slidesFontFile(face), descriptors).load());
  for (const attempt of attempts) {
    try {
      document.fonts.add(await attempt());
      return css;
    } catch {
      // 这条路取不到就换下一条。
    }
  }
  return null;
}

function requestFaces(api, faces) {
  const missing = faces.filter((face) => face.family && !loaded.has(faceKey(face)));
  const unique = [...new Map(missing.map((face) => [faceKey(face), face])).values()];
  if (!unique.length) return;
  const batch = api.slidesFonts(unique.map(({ family, bold, italic }) => ({ family, bold: !!bold, italic: !!italic })));
  unique.forEach((face, i) => {
    const entry = batch.then(async (result) => {
      const info = result?.faces?.[i];
      if (!info?.found) return null;
      return { bytes: bytesFromBase64(info.metrics), css: await registerForPainting(api, face, info) };
    });
    // 请求本身失败(daemon 重启等)不要记成「没有这个字体」,下次再试。
    entry.catch(() => loaded.delete(faceKey(face)));
    loaded.set(faceKey(face), entry);
  });
}

const take = (face) => loaded.get(faceKey(face)) ?? Promise.resolve(null);

// wanted 是引擎报告的 [{ family, bold, italic }];eastAsian 是整份文件主要的中文字体名。
// 返回引擎要的 fonts / fallbackFonts 和「画哪个字用哪个私有名」的查找函数。
export async function loadDeckFonts(api, wanted, eastAsian) {
  const faces = new Map();
  for (const face of wanted) {
    // 粗体和常规都备着,用户点加粗时不用再等。
    for (const bold of [face.bold, true, false]) {
      const item = { family: face.family, bold: !!bold, italic: !!face.italic };
      faces.set(faceKey(item), item);
    }
  }
  const backups = [eastAsian, ...SUBSTITUTE_FAMILIES].filter(Boolean)
    .flatMap((family) => [{ family, bold: false, italic: false }, { family, bold: true, italic: false }]);
  requestFaces(api, [...faces.values(), ...backups]);

  let backup = null;
  for (const face of backups.filter((item) => !item.bold)) {
    const regular = await take(face);
    if (regular) {
      backup = { family: face.family, regular, bold: await take({ ...face, bold: true }) };
      break;
    }
  }
  const fonts = [];
  const paint = new Map();
  await Promise.all([...faces.values()].map(async (face) => {
    const own = await take(face)
      ?? await take({ ...face, bold: false, italic: false })
      ?? (face.bold ? backup?.bold : null) ?? backup?.regular;
    if (!own) return;
    fonts.push({ ...face, bytes: own.bytes });
    paint.set(faceKey(face), own.css);
  }));
  const fallbackFonts = [];
  if (backup) {
    for (const [bold, entry] of [[false, backup.regular], [true, backup.bold]]) {
      if (!entry) continue;
      fallbackFonts.push({ family: backup.family, bold, italic: false, bytes: entry.bytes });
      const key = faceKey({ family: backup.family, bold, italic: false });
      if (!paint.has(key)) paint.set(key, entry.css);
    }
  }
  fallbackFonts.push({ family: FULL_WIDTH_FAMILY, bold: false, italic: false, bytes: fullWidthFont() });
  const cssFor = (font) => paint.get(faceKey(font))
    ?? paint.get(faceKey({ ...font, italic: false }))
    ?? paint.get(faceKey({ ...font, bold: false, italic: false })) ?? undefined;
  return { fonts, fallbackFonts, cssFor };
}
