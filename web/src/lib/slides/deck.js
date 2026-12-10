// 打开着的一份 PPT 在引擎里的样子:排版缓存、点中测试、画到画布。不负责加载引擎(见 engine.js),单测可直接用。
// 引擎是 WebAssembly,在本页面里同步运行;一页排版约 1–4 毫秒,拖动时每一步都用真实排版重画。
import { openPresentation, paintSlide, presentationImageBlob } from '@betteroffice/pptx';
import { correctGradients } from './frame.js';

export class SlideDeck {
  constructor(handle, cssFor) {
    this.handle = handle;
    this.cssFor = cssFor;
    this.frames = new Map();
    this.images = new Map();
    this.disposed = false;
    handle.setUndoCaptureMode('manual');
  }

  frame(index) {
    let frame = this.frames.get(index);
    if (!frame) {
      frame = correctGradients(this.handle.layoutSlide(index));
      this.frames.set(index, frame);
    }
    return frame;
  }

  // 内容变了就丢掉那一页的排版;不给页码时全部丢掉(增删页、撤销)。
  invalidate(index) {
    if (index === undefined) this.frames.clear();
    else this.frames.delete(index);
  }

  // 存成文件之后的样子。新加的页和对象在内存里没有文件编号(sourceId 是 0),存的时候才分到。
  savedSnapshot() {
    const handle = openPresentation(this.handle.save());
    const snapshot = handle.snapshot();
    handle.dispose();
    return snapshot;
  }

  hitTest(index, x, y) {
    this.handle.layoutSlide(index); // 引擎按最近一次排版的那页判断
    return this.handle.hitTest(x, y);
  }

  image = (assetId) => {
    if (!this.images.has(assetId)) {
      this.images.set(assetId, this.decodeImage(assetId).catch(() => null));
    }
    return this.images.get(assetId);
  };

  async decodeImage(assetId) {
    const svg = this.handle.metafileSvg(assetId);
    const blob = svg ? new Blob([svg], { type: 'image/svg+xml' }) : presentationImageBlob(this.handle.mediaBytes(assetId));
    const url = URL.createObjectURL(blob);
    try {
      const image = new Image();
      image.src = url;
      await image.decode();
      return image;
    } finally {
      URL.revokeObjectURL(url);
    }
  }

  // 先画到后备画布再一次换上去:取图片是异步的,直接画会闪白;整块替换也不留上一页的边缘。
  // transparent:只画内容、不铺底,用于把一个对象单独画成一层。
  async paint(canvas, frame, scale, { transparent = false, ...options } = {}) {
    if (!canvas || this.disposed) return;
    const dpr = globalThis.devicePixelRatio || 1;
    const width = Math.max(1, Math.round(frame.width * scale * dpr));
    const height = Math.max(1, Math.round(frame.height * scale * dpr));
    const state = canvas.aceSlidePaint ??= { token: 0, spare: document.createElement('canvas'), busy: false };
    state.token += 1;
    const { token } = state;
    const target = state.busy ? document.createElement('canvas') : state.spare;
    const usesSpare = target === state.spare;
    if (usesSpare) state.busy = true;
    try {
      target.width = width;
      target.height = height;
      const context = target.getContext('2d');
      if (!transparent) {
        context.fillStyle = '#fff';
        context.fillRect(0, 0, width, height);
      }
      await paintSlide(context, frame, dpr, scale, { resolveImage: this.image, fontFamily: this.cssFor, ...options });
      if (state.token !== token || this.disposed) return; // 期间又要画新的,这次作废
      if (canvas.width !== width || canvas.height !== height) {
        canvas.width = width;
        canvas.height = height;
      }
      canvas.style.width = `${frame.width * scale}px`;
      canvas.style.height = `${frame.height * scale}px`;
      const output = canvas.getContext('2d');
      output.globalCompositeOperation = 'copy';
      output.drawImage(target, 0, 0);
    } finally {
      if (usesSpare) state.busy = false;
    }
  }

  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    this.frames.clear();
    this.images.clear();
    this.handle.dispose();
  }
}
