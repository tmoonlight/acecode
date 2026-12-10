// 幻灯片引擎(@betteroffice/pptx)的打包处理,说明见 docs/slides.md。
//
// 包里默认会带上三样 ACECode 用不到的东西:
// - @betteroffice/fonts:从 jsdelivr / Google Fonts 取字体。ACECode 的字体由 daemon 从本机给,
//   内网断网也要能用,而且不该向外发请求,所以换成一个一用就报错的空模块;
// - 精简版引擎 pptx_wasm_lean(6.4 MB)和后台 Worker 会话:只用完整版、只在页面里跑。
// 升级引擎后代码形状变了就直接让构建失败,免得这些东西悄悄回来。

const FONT_MODULES = new Set(['@betteroffice/fonts', '@betteroffice/fonts/progressive']);
const STUB_ID = '\0ace-slides-no-bundled-fonts';
const ENGINE_PATH = '/@betteroffice/pptx/dist/';
export const UNUSED_ENGINE_ASSETS = Object.freeze([
  'new URL("./generated/pptx_wasm_lean_bg.wasm",import.meta.url)',
  'new URL("./pptxSessionWorker.mjs",import.meta.url)',
]);

const STUB_SOURCE = `
const unavailable = () => { throw new Error('Slide fonts come from the ACECode daemon'); };
export default unavailable;
`;

export function stripUnusedEngineAssets(code) {
  const found = [];
  let next = code;
  for (const asset of UNUSED_ENGINE_ASSETS) {
    for (const form of [asset, asset.replaceAll('"', "'")]) {
      if (!next.includes(form)) continue;
      next = next.split(form).join('new URL("about:blank")');
      found.push(asset);
    }
  }
  return { code: next, found };
}

export default function slidesEnginePlugin() {
  const found = new Set();
  let engineSeen = false;
  return {
    name: 'ace-slides-engine',
    enforce: 'pre',
    config: () => ({ optimizeDeps: { exclude: ['@betteroffice/pptx'] } }),
    buildStart() {
      found.clear();
      engineSeen = false;
    },
    resolveId(id) {
      return FONT_MODULES.has(id) ? STUB_ID : null;
    },
    load(id) {
      return id === STUB_ID ? { code: STUB_SOURCE, syntheticNamedExports: 'default' } : null;
    },
    transform(code, id) {
      if (!id.replaceAll('\\', '/').includes(ENGINE_PATH)) return null;
      engineSeen = true;
      const result = stripUnusedEngineAssets(code);
      result.found.forEach((asset) => found.add(asset));
      return result.found.length ? { code: result.code, map: null } : null;
    },
    buildEnd(error) {
      if (error || !engineSeen) return;
      const missing = UNUSED_ENGINE_ASSETS.filter((asset) => !found.has(asset));
      if (missing.length) {
        this.error(`@betteroffice/pptx changed shape, check scripts/slides-engine-vite.mjs: ${missing.join(', ')}`);
      }
    },
  };
}
