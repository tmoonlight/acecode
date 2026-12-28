import { downloadBlob, revokeObjectUrl } from './downloadBlob.js';

export const MERMAID_EXPORT_TARGET_SELECTOR = '[data-mermaid-export-target="true"]';
export const MAX_MERMAID_EXPORT_SOURCE_BYTES = 64 * 1024;
export const MAX_MERMAID_EXPORT_SVG_BYTES = 4 * 1024 * 1024;
export const MAX_MERMAID_EXPORT_DIMENSION = 32768;
export const MERMAID_PNG_PREFERRED_SCALE = 2;
export const MERMAID_PNG_MAX_DIMENSION = 8192;
export const MERMAID_PNG_MAX_PIXELS = 16 * 1024 * 1024;

const exportTargets = new WeakMap();

function utf8ByteLength(value) {
  return new TextEncoder().encode(String(value || '')).byteLength;
}

function errorMessage(error, fallback = 'export unavailable') {
  return String(error?.message || error || fallback);
}

function failed(error) {
  return { ok: false, error: errorMessage(error) };
}

export function normalizeMermaidExportDetail(detail) {
  if (!detail || typeof detail !== 'object') return null;
  const source = typeof detail.source === 'string' ? detail.source : '';
  const svg = typeof detail.svg === 'string' ? detail.svg : '';
  const width = Number(detail.width);
  const height = Number(detail.height);
  if (!source.trim() || utf8ByteLength(source) > MAX_MERMAID_EXPORT_SOURCE_BYTES
      || !svg.trimStart().startsWith('<svg')
      || utf8ByteLength(svg) > MAX_MERMAID_EXPORT_SVG_BYTES
      || !Number.isFinite(width) || !Number.isFinite(height)
      || width <= 0 || height <= 0
      || width > MAX_MERMAID_EXPORT_DIMENSION
      || height > MAX_MERMAID_EXPORT_DIMENSION) {
    return null;
  }
  return Object.freeze({
    type: 'mermaid',
    source,
    svg,
    width,
    height,
    theme: detail.theme === 'dark' ? 'dark' : 'light',
  });
}

function isWeakMapKey(value) {
  return (typeof value === 'object' && value !== null) || typeof value === 'function';
}

export function unregisterMermaidExportTarget(element) {
  if (!isWeakMapKey(element)) return;
  exportTargets.delete(element);
  try {
    element.removeAttribute?.('data-mermaid-export-target');
  } catch {
    // A detached host may no longer expose mutable attributes.
  }
}

export function registerMermaidExportTarget(element, detail) {
  if (!isWeakMapKey(element)) return null;
  const normalized = normalizeMermaidExportDetail(detail);
  if (!normalized) {
    unregisterMermaidExportTarget(element);
    return null;
  }
  exportTargets.set(element, normalized);
  try {
    element.setAttribute?.('data-mermaid-export-target', 'true');
  } catch {
    exportTargets.delete(element);
    return null;
  }
  return normalized;
}

export function mermaidExportTargetFromElement(target) {
  const element = target?.closest?.(MERMAID_EXPORT_TARGET_SELECTOR);
  return isWeakMapKey(element) ? exportTargets.get(element) || null : null;
}

export function mermaidFamilyFromSource(source) {
  const header = String(source || '').split(/\r?\n/g).find((line) => {
    const trimmed = line.trim();
    return trimmed && !trimmed.startsWith('%%');
  })?.trim() || '';
  if (/^(?:flowchart|graph)\b/i.test(header)) return 'flowchart';
  if (/^stateDiagram(?:-v2)?\b/i.test(header)) return 'state';
  if (/^classDiagram\b/i.test(header)) return 'class';
  if (/^erDiagram\b/i.test(header)) return 'er';
  if (/^sequenceDiagram\b/i.test(header)) return 'sequence';
  return 'diagram';
}

export function mermaidExportFilename(detail, format) {
  const family = mermaidFamilyFromSource(detail?.source);
  const extension = format === 'source' ? 'mmd' : String(format || '').toLowerCase();
  return `mermaid_${family.replace(/-/g, '_')}.${extension || 'txt'}`;
}

export function mermaidPngDimensions(width, height, {
  preferredScale = MERMAID_PNG_PREFERRED_SCALE,
  maxDimension = MERMAID_PNG_MAX_DIMENSION,
  maxPixels = MERMAID_PNG_MAX_PIXELS,
} = {}) {
  const logicalWidth = Number(width);
  const logicalHeight = Number(height);
  const preferred = Number(preferredScale);
  const dimensionLimit = Number(maxDimension);
  const pixelLimit = Number(maxPixels);
  if (!Number.isFinite(logicalWidth) || !Number.isFinite(logicalHeight)
      || !Number.isFinite(preferred) || !Number.isFinite(dimensionLimit)
      || !Number.isFinite(pixelLimit) || logicalWidth <= 0 || logicalHeight <= 0
      || preferred <= 0 || dimensionLimit < 1 || pixelLimit < 1) {
    return null;
  }

  const scale = Math.min(
    preferred,
    dimensionLimit / logicalWidth,
    dimensionLimit / logicalHeight,
    Math.sqrt(pixelLimit / (logicalWidth * logicalHeight)),
  );
  if (!Number.isFinite(scale) || scale <= 0) return null;
  const outputWidth = Math.max(1, Math.floor(logicalWidth * scale));
  const outputHeight = Math.max(1, Math.floor(logicalHeight * scale));
  return {
    width: outputWidth,
    height: outputHeight,
    scale: Math.min(outputWidth / logicalWidth, outputHeight / logicalHeight),
  };
}

function loadImage(objectUrl, ImageType) {
  return new Promise((resolve, reject) => {
    if (typeof ImageType !== 'function') {
      reject(new Error('image decoder unavailable'));
      return;
    }
    let image;
    try {
      image = new ImageType();
    } catch (error) {
      reject(error);
      return;
    }
    image.decoding = 'async';
    image.onload = () => resolve(image);
    image.onerror = () => reject(new Error('SVG image decode failed'));
    try {
      image.src = objectUrl;
    } catch (error) {
      reject(error);
    }
  });
}

function canvasPngBlob(canvas) {
  return new Promise((resolve, reject) => {
    if (typeof canvas?.toBlob !== 'function') {
      reject(new Error('PNG encoder unavailable'));
      return;
    }
    try {
      canvas.toBlob((blob) => {
        if (blob) resolve(blob);
        else reject(new Error('PNG encoding failed'));
      }, 'image/png');
    } catch (error) {
      reject(error);
    }
  });
}

async function mermaidPngBlob(payload, svgBlob, {
  document: doc = globalThis.document,
  URLApi = globalThis.URL,
  ImageType = globalThis.Image,
  rasterLimits,
}) {
  if (typeof doc?.createElement !== 'function'
      || typeof URLApi?.createObjectURL !== 'function') {
    throw new Error('PNG export unavailable');
  }
  const dimensions = mermaidPngDimensions(payload.width, payload.height, rasterLimits);
  if (!dimensions) throw new Error('invalid PNG dimensions');

  const svgUrl = URLApi.createObjectURL(svgBlob);
  if (!svgUrl) throw new Error('SVG decode URL unavailable');
  try {
    const image = await loadImage(svgUrl, ImageType);
    const canvas = doc.createElement('canvas');
    canvas.width = dimensions.width;
    canvas.height = dimensions.height;
    const context = canvas.getContext?.('2d');
    if (!context) throw new Error('canvas unavailable');
    context.fillStyle = payload.theme === 'dark' ? '#333333' : '#ffffff';
    context.fillRect(0, 0, dimensions.width, dimensions.height);
    context.drawImage(image, 0, 0, dimensions.width, dimensions.height);
    return await canvasPngBlob(canvas);
  } finally {
    revokeObjectUrl(URLApi, svgUrl);
  }
}

async function saveToHandle(handle, blob) {
  const writable = await handle.createWritable();
  try {
    await writable.write(blob);
    await writable.close();
  } catch (error) {
    try { await writable.abort(); } catch { /* The stream may already be closed. */ }
    throw error;
  }
  return { ok: true, filename: handle.name };
}

export async function exportMermaidAsset(detail, format, {
  nativeSave,
  win = globalThis.window,
  BlobType = globalThis.Blob,
  ...options
} = {}) {
  if (!['png', 'svg', 'source'].includes(format)) return failed('unsupported Mermaid export format');
  const payload = normalizeMermaidExportDetail(detail);
  if (!payload) return failed('invalid Mermaid export payload');
  const filename = mermaidExportFilename(payload, format);

  // Ask during the menu click, before PNG decoding can consume user activation.
  let handle;
  if (!nativeSave && win?.isSecureContext !== false && typeof win?.showSaveFilePicker === 'function') {
    const mime = { png: 'image/png', svg: 'image/svg+xml', source: 'text/plain' }[format];
    try {
      handle = await win.showSaveFilePicker({
        suggestedName: filename,
        types: [{ accept: { [mime]: [filename.slice(filename.lastIndexOf('.'))] } }],
      });
    } catch (error) {
      if (error?.name === 'AbortError') return { ok: true, cancelled: true };
      if (!['SecurityError', 'NotSupportedError'].includes(error?.name)) return failed(error);
    }
  }

  try {
    const text = format === 'source' ? payload.source : payload.svg;
    const type = format === 'source' ? 'text/plain;charset=utf-8' : 'image/svg+xml;charset=utf-8';
    const original = new BlobType([text], { type });
    const blob = format === 'png' ? await mermaidPngBlob(payload, original, options) : original;
    if (nativeSave) {
      const result = await nativeSave(filename, blob);
      if (result?.ok && result.cancelled) return { ok: true, cancelled: true };
      if (!result?.ok || !result.path) return failed(result?.error || 'native save unavailable');
      return { ok: true, filename: result.filename, path: result.path };
    }
    if (handle) return await saveToHandle(handle, blob);
    const result = downloadBlob(blob, filename, options);
    return result.ok ? { ...result, downloaded: true } : result;
  } catch (error) {
    return failed(error?.body?.error || error);
  }
}
