// Word 预览里的图片(和嵌入的字体)。预览库每画一处就解压一次、新占一个 blob 地址,而且从不释放:改几个字、重画几遍,
// 图片就在内存里存了好几份。这里让同一张图只有一份,文件改过以后没变的接着用,不用的由 documentStore.js 释放。
// 让 parsed 画图时用共享的地址。before 是正显示着的那份内容的图片。返回 Map:哪张图 → 它的地址(还没取到时是 Promise)。
export function shareImages(parsed, before) {
  const images = new Map();
  const { loadResource, blobToURL } = parsed;
  const load = (part, id, draw) => {
    const path = parsed.getPathById(part, id);
    const { crc32, uncompressedSize } = (path && parsed._package?.get(path)?._data) || {};
    const key = crc32 === undefined ? path : `${path}|${crc32}|${uncompressedSize}`; // 没有校验和就只在这一份内容里共用
    if (!images.has(key)) images.set(key, (crc32 !== undefined && before?.get(key)) || draw());
    return images.get(key);
  };
  const image = (part, id) => load(part, id, async () => blobToURL.call(parsed, await loadResource.call(parsed, part, id, 'blob')));
  const { loadFont } = parsed;
  Object.assign(parsed, {
    loadDocumentImage: async (id, part) => image(part ?? parsed.documentPart, id),
    loadNumberingImage: async (id) => image(parsed.numberingPart, id),
    loadFont: async (id, key) => load(parsed.fontTablePart, id, () => loadFont.call(parsed, id, key)),
  });
  return images;
}

// 释放 images 里 kept 用不到的。
export function releaseImages(images, kept) {
  const used = new Set(kept?.values());
  for (const image of images?.values() ?? []) {
    if (!used.has(image)) void Promise.resolve(image).then((url) => { if (url) URL.revokeObjectURL(url); }, () => {});
  }
}
