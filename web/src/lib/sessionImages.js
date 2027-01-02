// 当前会话里的图片,按对话顺序排成一列,供大图层左右切换。
//
// 从对话记录算,不从页面上找:页面只挂着尾部一段(transcriptWindow.js),收起来的图像行
// 也不在页面上。一张图的身份是「哪一行的第几张」(key),不是附件 id 或地址 —— 同一张图
// 读两次时附件 id、地址、消息 id 全都相同(scripts/test-image-preview-duplicates.mjs)。

import { attachmentsFromContentParts, isImageAttachment } from './messageAttachments.js';
import {
  contentPartsWithoutAnnotationScreenshots,
  pageAnnotationCardFromContexts,
  pageAnnotationScreenshots,
} from './pageAnnotationMessage.js';
import { renderableImageAttachments } from './transcriptProjection.js';

export function attachmentImageSource(attachment) {
  return String(
    attachment?.blob_url || attachment?.preview_url || attachment?.url || '',
  ).trim();
}

// 附件 → 大图层要的样子;不是图片或没有地址的去掉。
export function previewImages(attachments) {
  return (Array.isArray(attachments) ? attachments : [])
    .filter((attachment) => isImageAttachment(attachment) && attachmentImageSource(attachment))
    .map((attachment) => ({ src: attachmentImageSource(attachment), alt: attachment.name || 'attachment' }));
}

// 与消息里画出来的顺序一致:缩略图条在前,网页批注的截图在批注卡片里、排在后面。
function messageAttachments(item) {
  const parts = item.contentParts;
  if (!Array.isArray(parts) || parts.length === 0) return [];
  if (item.role !== 'user' || !pageAnnotationCardFromContexts(parts)) return attachmentsFromContentParts(parts);
  return [
    ...attachmentsFromContentParts(contentPartsWithoutAnnotationScreenshots(parts)),
    ...pageAnnotationScreenshots(parts),
  ];
}

export function sessionImagesFromItems(items) {
  const images = [];
  for (const item of Array.isArray(items) ? items : []) {
    if (!item) continue;
    const attachments = item.kind === 'msg' ? messageAttachments(item) : renderableImageAttachments(item);
    previewImages(attachments).forEach((image, slot) => {
      images.push({ ...image, key: `${item.id}:${slot}`, row: String(item.id) });
    });
  }
  return images;
}

// 点的是清单里的哪一张。row 是那一行(图像分组时是组里的第一个工具),occurrence 是同一行里
// 它前面还有几张同地址的图。图像分组的图在清单里是连着的,所以从行首往后数就行。
export function findSessionImage(images, { row = '', src = '', occurrence = 0 } = {}) {
  if (!src) return -1;
  const start = images.findIndex((image) => image.row === String(row));
  let left = occurrence;
  for (let index = Math.max(0, start); index < images.length; index += 1) {
    if (images[index].src !== src) continue;
    if (left === 0) return index;
    left -= 1;
  }
  return images.findIndex((image) => image.src === src);
}

// 正在看的那张现在排第几。补进更早的历史、来了新图都会让序号移位,所以先按 key 认;
// 记录整份重建会换掉行 id,这时取同一地址里离原来位置最近的。认不出来返回 -1。
export function locateImage(images, current) {
  if (!current?.src) return -1;
  const exact = images.findIndex((image) => image.key === current.key && image.src === current.src);
  if (exact >= 0) return exact;
  let best = -1;
  images.forEach((image, index) => {
    if (image.src !== current.src) return;
    if (best < 0 || Math.abs(index - current.index) < Math.abs(best - current.index)) best = index;
  });
  return best;
}

// 从现在这张走一步;到头了就停在原处。
export function stepImage(images, current, delta) {
  const index = locateImage(images, current);
  const next = index < 0 ? null : images[index + delta];
  return next ? { ...next, index: index + delta } : current;
}
