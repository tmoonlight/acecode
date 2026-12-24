// Word 预览里共用的图片(docs/documents.md)。
import assert from 'node:assert/strict';
import test from 'node:test';
import { loadRunningImages, releaseImages, shareImages, showImages } from './wordImages.js';

const tick = () => new Promise((resolve) => { setTimeout(resolve); });

// 假的预览库文档:每张图按路径取,记下解压过哪些。
function fakeDocument(files) {
  const document = {
    documentPart: 'body', numberingPart: 'numbering', fontTablePart: 'fonts', loads: [],
    _package: { get: (path) => ({ _data: files[path] }) },
    getPathById: (_, id) => id,
    async loadResource(_, id) { document.loads.push(id); return { id }; },
    blobToURL: (blob) => URL.createObjectURL(blob),
    async loadFont(id) { return document.blobToURL({ id }); },
  };
  return document;
}

// 画了几张图的一页:src 是预览库写上去的地址。
async function draw(document, ids) {
  const pictures = await Promise.all(ids.map(async (id) => {
    const attributes = { src: await document.loadDocumentImage(id) };
    return { localName: 'img', getAttribute: (name) => attributes[name], setAttribute: (name, value) => { attributes[name] = value; } };
  }));
  return { pictures, querySelectorAll: () => pictures.filter((picture) => picture.getAttribute('src').startsWith('data:')), shown: () => pictures.map((picture) => picture.getAttribute('src').split('#')[0]) };
}

// 记着哪些地址还占着内存。
function watchUrls(context) {
  const { createObjectURL, revokeObjectURL } = URL;
  const alive = new Set();
  let made = 0;
  URL.createObjectURL = ({ id }) => { const url = `blob:${id}${made += 1}`; alive.add(url); return url; };
  URL.revokeObjectURL = (url) => { alive.delete(url); };
  context.after(() => Object.assign(URL, { createObjectURL, revokeObjectURL }));
  return alive;
}
const direct = (change) => change();
const sized = (crc32) => ({ crc32, uncompressedSize: 10 });

// 场景:打开一份有很多大图的文档。
// 期望:画的时候一张都不解压,文字先显示;随后按先后一张张换上,同一张图只解压一次。回归:以前要等全部图片解压完才看得见文字。
test('text does not wait for pictures, which follow in order', async (context) => {
  watchUrls(context);
  const document = fakeDocument({ a: sized(1), b: sized(2) });
  const images = shareImages(document, undefined);
  const page = await draw(document, ['a', 'b', 'a']);
  assert.deepEqual(document.loads, []);
  let changes = 0;
  await showImages(page, images, (change) => { changes += 1; change(); });
  assert.deepEqual(page.shown(), ['blob:a1', 'blob:b2', 'blob:a1']);
  assert.deepEqual([document.loads, changes], [['a', 'b'], 2]);
});

// 场景:改了几个字重画一遍,其中一张图换过内容;最后关掉文件。
// 期望:没变的图重画时马上就有、不再解压;换掉的和最后剩下的都释放。回归:以前每重画一遍就多占一整份,从不释放。
test('pictures are carried over to the next drawing and released afterwards', async (context) => {
  const alive = watchUrls(context);
  const first = fakeDocument({ a: sized(1), b: sized(2) });
  const images = shareImages(first, undefined);
  await showImages(await draw(first, ['a', 'b']), images, direct);

  const second = fakeDocument({ a: sized(1), b: sized(3) });
  const next = shareImages(second, images);
  const page = await draw(second, ['a', 'b']);
  const showing = showImages(page, next, direct);
  assert.equal(page.shown()[0], 'blob:a1', '不能先空一下再出来');
  await showing;
  assert.deepEqual([page.shown(), second.loads], [['blob:a1', 'blob:b3'], ['b']]);
  releaseImages(images, next);
  assert.deepEqual([...alive].sort(), ['blob:a1', 'blob:b3']);
  releaseImages(next, null);
  assert.equal(alive.size, 0);
});

// 场景:图片还没解压完就关掉了文件。
// 期望:没开始的不再解压,正在解压的一出来就释放,不会永远占着内存。
test('pictures still being read when the file is closed are released too', async (context) => {
  const alive = watchUrls(context);
  const document = fakeDocument({ a: sized(1), b: sized(2) });
  const images = shareImages(document, undefined);
  const showing = showImages(await draw(document, ['a', 'b']), images, direct);
  await tick();
  releaseImages(images, null);
  await showing;
  await tick();
  assert.deepEqual([alive.size, document.loads], [0, ['a']]);
});

// 场景:页眉里有公司标志,每一页都会复制一份。
// 期望:复制之前就已经换上真的图。
test('pictures in headers are there before they are copied', async (context) => {
  watchUrls(context);
  const document = fakeDocument({ logo: sized(1) });
  const images = shareImages(document, undefined);
  const header = await draw(document, ['logo']);
  await loadRunningImages([header], images);
  assert.deepEqual(header.shown(), ['blob:logo1']);
});

// 场景:取不到校验和(预览库换了压缩包实现)。
// 期望:只在同一份内容里共用,不拿上一份的图来用,免得换过的图还显示旧的。
test('without a checksum pictures are not carried over', async (context) => {
  watchUrls(context);
  const first = fakeDocument({});
  const images = shareImages(first, undefined);
  await showImages(await draw(first, ['a', 'a']), images, direct);
  assert.deepEqual(first.loads, ['a']);
  const second = fakeDocument({});
  const next = shareImages(second, images);
  await showImages(await draw(second, ['a']), next, direct);
  assert.deepEqual(second.loads, ['a']);
});
