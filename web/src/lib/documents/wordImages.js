// Word 预览里的图片(和嵌入的字体)。预览库每画一处就解压一次、新占一个 blob 地址,而且从不释放:改几个字、重画几遍,
// 图片就在内存里存了好几份。这里让同一张图只有一份,文件改过以后没变的接着用,不用的由 documentStore.js 释放。
//
// 图片占多大地方写在文件里,不用等它解压:先画一个空的占着,文字显示出来以后再一张一张换上(showImages)。
const EMPTY = 'data:image/gif;base64,R0lGODlhAQABAAAAACH5BAEKAAEALAAAAAABAAEAAAICTAEAOw==#';

// 让 parsed 画图时用共享的地址。before 是正显示着的那份内容的图片。返回 Map:哪张图 → { url, load() }。
export function shareImages(parsed, before) {
  const images = new Map();
  const { loadResource, blobToURL, loadFont } = parsed;
  const find = (part, id, read) => {
    const path = parsed.getPathById(part, id);
    const { crc32, uncompressedSize } = (path && parsed._package?.get(path)?._data) || {};
    const key = crc32 === undefined ? path : `${path}|${crc32}|${uncompressedSize}`; // 没有校验和就只在这一份内容里共用
    if (!images.has(key)) images.set(key, (crc32 !== undefined && before?.get(key)) || shared(read));
    return [key, images.get(key)];
  };
  const image = (part, id) => find(part, id, async () => blobToURL.call(parsed, await loadResource.call(parsed, part, id, 'blob')));
  Object.assign(parsed, {
    loadDocumentImage: async (id, part) => `${EMPTY}${encodeURIComponent(image(part ?? parsed.documentPart, id)[0])}`,
    // 项目符号的图和字体写进了样式表,换不了,画之前就要有。
    loadNumberingImage: async (id) => image(parsed.numberingPart, id)[1].load(),
    loadFont: async (id, key) => find(parsed.fontTablePart, id, () => loadFont.call(parsed, id, key))[1].load(),
  });
  return images;
}

function shared(read) {
  let reading = null;
  const entry = {
    url: '',
    released: false,
    load() {
      reading ??= read().then((url) => {
        entry.url = url || '';
        if (entry.released) entry.release();
        return url;
      });
      return reading;
    },
    release() {
      entry.released = true;
      if (entry.url) URL.revokeObjectURL(entry.url);
    },
  };
  return entry;
}

// root 里还空着的图:[元素, 属性名, 哪张图]。
const emptyImages = (root, images) => [...root.querySelectorAll(`img[src^="${EMPTY}"], image[href^="${EMPTY}"]`)].map((element) => {
  const name = element.localName === 'img' ? 'src' : 'href';
  return [element, name, images.get(decodeURIComponent(element.getAttribute(name).slice(EMPTY.length)))];
});

// 页眉页脚里的图要先有:它们随后每一页复制一份,复制走的就换不到了。
export async function loadRunningImages(roots, images) {
  const places = roots.flatMap((root) => emptyImages(root, images));
  await Promise.all(places.map(async ([element, name, entry]) => {
    const url = await entry?.load().catch(() => '');
    if (url) element.setAttribute(name, url);
  }));
}

// 给正文里空着的图换上内容:已经解压过的马上换,其余的按先后一张一张来,免得一下子占住页面。
// change 用来包住对页面的改动。
export async function showImages(host, images, change) {
  const waiting = new Map();
  for (const [element, name, entry] of emptyImages(host, images)) {
    if (entry?.url) element.setAttribute(name, entry.url);
    else if (entry) waiting.set(entry, [...waiting.get(entry) ?? [], [element, name]]);
  }
  for (const [entry, places] of waiting) {
    await new Promise((resolve) => { setTimeout(resolve); }); // 先让页面显示、响应
    const url = entry.released ? '' : await entry.load().catch(() => '');
    if (url) change(() => places.forEach(([element, name]) => element.setAttribute(name, url)));
  }
}

// 释放 images 里 kept 用不到的。
export function releaseImages(images, kept) {
  const used = new Set(kept?.values());
  for (const image of images?.values() ?? []) if (!used.has(image)) image.release();
}
