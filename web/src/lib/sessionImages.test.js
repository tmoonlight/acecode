import assert from 'node:assert/strict';
import {
  findSessionImage, locateImage, previewImages, sessionImagesFromItems, stepImage,
} from './sessionImages.js';

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

const picture = (name, url = `/blob/${name}`) => ({ id: name, name, kind: 'image', mime_type: 'image/png', blob_url: url });
const part = (attachment) => ({ type: attachment.kind, attachment });
const message = (id, role, ...attachments) => ({ id, kind: 'msg', role, content: '', contentParts: attachments.map(part) });
const tool = (id, ...attachments) => ({ id, kind: 'tool', tool: { tool: 'file_read', toolCallId: id, attachments } });
const names = (images) => images.map((image) => image.alt).join(' ');

// 触发场景:用户发图、AI 读图、回复带图,中间夹着没有图的行、普通文件和没有地址的图片。
// 期望行为:按对话顺序排成一列;不是图片的和画不出来的不算。
run('pictures of a conversation line up in transcript order', () => {
  const images = sessionImagesFromItems([
    message('u1', 'user', picture('a.png'), { id: 'f', name: 'notes.txt', kind: 'file', blob_url: '/blob/notes' }),
    { id: 't0', kind: 'tool', tool: { tool: 'bash', attachments: [] } },
    tool('t1', picture('b.png'), { id: 'x', name: 'x.png', kind: 'image' }),
    message('a1', 'assistant', picture('c.png')),
  ]);
  assert.equal(names(images), 'a.png b.png c.png');
  assert.deepEqual(images.map((image) => image.key), ['u1:0', 't1:0', 'a1:0']);
  assert.deepEqual(previewImages([{ name: 'x', kind: 'image' }]), []);
});

// 触发场景:带网页批注的消息里,截图排在用户自己贴的图前面。
// 期望行为:截图排到后面,与消息里「缩略图条在上、批注卡片在下」的顺序一致。
run('annotation screenshots follow the pictures the user attached', () => {
  const images = sessionImagesFromItems([{
    id: 'u1', kind: 'msg', role: 'user', content: '', contentParts: [
      part(picture('page-annotations-1.png')),
      part(picture('mine.png')),
      { type: 'page_annotations_context', context: { type: 'page_annotations', pages: [
        { title: '首页', shot: 'page-annotations-1.png', annotations: [{ number: 1, description: '改大一点' }] },
      ] } },
    ],
  }]);
  assert.equal(names(images), 'mine.png page-annotations-1.png');
});

// 触发场景:同一张图在会话里读了三次,其中两次在同一行(附件 id、地址都一样)。
// 期望行为:点哪张就从哪张开始。回归:按地址找会一律落到第一次出现的那张,计数和前后都不对。
run('the clicked copy of a repeated picture is the one that opens', () => {
  const same = picture('same.png');
  const images = sessionImagesFromItems([
    tool('t1', same), message('u2', 'user', picture('between.png')), tool('t2', same), tool('t3', same),
  ]);
  const at = (row, occurrence) => findSessionImage(images, { row, src: '/blob/same.png', occurrence });
  assert.equal(at('t1', 0), 0);
  // t2、t3 相邻,页面上合成一行,行 id 是 t2。
  assert.equal(at('t2', 0), 2);
  assert.equal(at('t2', 1), 3);
  assert.equal(at('gone', 0), 0);
  assert.equal(findSessionImage(images, { row: 't1', src: '/blob/other.png' }), -1);
});

// 触发场景:正看着一张图时,前面补进更早的历史;随后记录整份重建,行 id 全换了。
// 期望行为:还是同一张图,前后仍是原来的邻居;重建后取离原来位置最近的那张同地址的图。
run('the picture on screen survives older history and rebuilt rows', () => {
  const same = picture('same.png');
  const rows = [tool('t1', same), message('u2', 'user', picture('mid.png')), tool('t2', same)];
  const before = sessionImagesFromItems(rows);
  const current = { ...before[2], index: 2 };
  const grown = sessionImagesFromItems([message('old', 'user', picture('old.png')), ...rows]);
  assert.equal(locateImage(grown, current), 3);
  assert.equal(stepImage(grown, current, -1).alt, 'mid.png');
  const rebuilt = sessionImagesFromItems(rows.map((row) => ({ ...row, id: `new-${row.id}` })));
  assert.equal(locateImage(rebuilt, current), 2);
  assert.equal(locateImage(rebuilt, { src: '/blob/deleted.png', key: 'x', index: 0 }), -1);
});

// 触发场景:在第一张往前、最后一张往后。
// 期望行为:停在原处,不绕回另一头。
run('stepping past either end stays put', () => {
  const images = sessionImagesFromItems([tool('t1', picture('a.png'), picture('b.png'))]);
  const first = { ...images[0], index: 0 };
  assert.equal(stepImage(images, first, -1), first);
  const last = stepImage(images, first, 1);
  assert.equal(last.alt, 'b.png');
  assert.equal(stepImage(images, last, 1), last);
  assert.equal(stepImage(images, null, 1), null);
});
