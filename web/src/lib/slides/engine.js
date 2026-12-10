// 加载幻灯片引擎(@betteroffice/pptx,Apache-2.0)并打开一份文件。
import { fontPreflight, initWasm, openPresentation, preloadPreflightWasm } from '@betteroffice/pptx';
import engineUrl from '../../../node_modules/@betteroffice/pptx/dist/generated/pptx_wasm_bg.wasm?url';
import preflightUrl from '../../../node_modules/@betteroffice/pptx/dist/generated/preflight/pptx_preflight_bg.wasm?url';
import { SlideDeck } from './deck.js';
import { loadDeckFonts } from './fonts.js';

let ready = null;
function initSlidesEngine() {
  ready ??= Promise.all([initWasm(engineUrl), preloadPreflightWasm(preflightUrl)]).catch((error) => {
    ready = null; // 没加载成功下次再试
    throw error;
  });
  return ready;
}

export async function openSlideDeck(api, bytes, eastAsianFont) {
  await initSlidesEngine();
  const probe = openPresentation(bytes);
  const count = probe.snapshot().slides.length;
  probe.dispose();
  const wanted = [];
  for (let i = 0; i < count; i += 1) wanted.push(...(await fontPreflight(bytes, i)).faces);
  const { fonts, fallbackFonts, cssFor } = await loadDeckFonts(api, wanted, eastAsianFont);
  return new SlideDeck(openPresentation(bytes, { fonts, fallbackFonts }), cssFor);
}
