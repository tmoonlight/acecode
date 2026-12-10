// 一份打开着的 PPT:内容、选中、改字、撤销、自动保存、AI 修改。界面只读它的状态,所有修改都走这里。
//
// - 撤销栈用引擎自己的那一条:拖动、打字、AI 修改都在里面。
// - 自动保存:停手 600 毫秒后整份交给 daemon;磁盘上的文件在别处被改过就停下来问,绝不覆盖。
// - 页签切走时界面会卸载,这个对象不跟着销毁(见 slideDocuments.js),回来时撤销历史还在。
import { alignRects, shapeRect, toEmuRect, unionRects } from './geometry.js';
import { correctGradients, describeText, textBoxesOf } from './frame.js';
import { planDelete, stepCharacter, stepWord, storyText } from './text.js';
import { describeSlideForAi, parseAiEdit, selectedRefs } from './aiEdit.js';

const MAX_VERSIONS = 10;
const MAX_VERSION_BYTES = 50 * 1024 * 1024;
const SAVE_DELAY_MS = 600;
const RETRY_DELAY_MS = 5000;
const TYPING_MERGE_MS = 1000;

const ORDER_METHODS = Object.freeze({
  front: 'bringShapeToFront', back: 'sendShapeToBack', forward: 'bringShapeForward', backward: 'sendShapeBackward',
});

export function slideErrorMessage(error) {
  const text = String(error?.message ?? error ?? '');
  if (/was not found/.test(text)) return '组合里的单个形状还不能直接修改';
  if (/(fill|outline|stroke)/i.test(text) && /(only|support|preset)/i.test(text)) return '这种对象不能改填充或边框';
  return text;
}

const openWithEngine = (...args) => import('./engine.js').then((module) => module.openSlideDeck(...args));

export class SlideEditorStore {
  constructor(api, cwd, path, { openDeck = openWithEngine } = {}) {
    this.openDeck = openDeck;
    this.api = api;
    this.cwd = cwd;
    this.path = path;
    this.listeners = new Set();
    this.version = 0;
    this.status = 'loading'; // loading | ready | error
    this.loadError = null;
    this.deck = null;
    this.snapshot = null;
    this.slideIndex = 0;
    this.selection = [];
    this.editing = null; // { storyId, anchor, focus }
    this.pendingStyle = null; // 光标处先点了加粗,下一个字才用上
    this.editable = false;
    this.saveState = 'saved'; // saved | saving | failed | busy
    this.conflict = '';
    this.error = '';
    this.aiJob = null;
    this.review = null;
    this.slideVersions = new Map();
    this.generation = 0;
    // 文件在别处被改过(对话里的 AI、PowerPoint)时,改之前的整份内容。引擎自己的撤销历史跟着旧内容没了,
    // 撤销到头就接着退回这里的版本。
    this.diskBytes = null;
    this.earlier = [];
    this.later = [];
    this.restoring = false;
  }

  subscribe = (listener) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  getVersion = () => this.version;

  emit() {
    this.version += 1;
    this.listeners.forEach((listener) => listener());
  }

  // ---- 打开 / 重新读取 ------------------------------------------------------------

  async load({ keepPlace = false } = {}) {
    const token = this.loadToken = {};
    try {
      const file = await this.api.readSlides(this.cwd, this.path);
      const deck = await this.openDeck(this.api, file.bytes, file.eastAsianFont);
      if (this.loadToken !== token || this.disposed) {
        deck.dispose();
        return;
      }
      if (this.deck && !this.restoring && file.revision !== this.revision) {
        this.rememberVersion(this.dirty ? this.deck.handle.save() : this.diskBytes);
      }
      this.deck?.dispose();
      this.deck = deck;
      this.diskBytes = file.bytes;
      this.snapshot = deck.handle.snapshot();
      this.revision = file.revision;
      this.editable = file.editable;
      this.status = 'ready';
      this.loadError = null;
      this.generation += 1;
      this.slideVersions.clear();
      this.slideIndex = keepPlace ? Math.min(this.slideIndex, this.snapshot.slides.length - 1) : 0;
      Object.assign(this, {
        selection: [], editing: null, pendingStyle: null, review: null, aiJob: null,
        conflict: '', error: '', saveState: 'saved', dirty: false,
      });
    } catch (error) {
      if (this.loadToken !== token || this.disposed) return;
      this.status = this.deck ? this.status : 'error';
      this.loadError = error;
      if (this.deck) this.error = slideErrorMessage(error);
    }
    this.emit();
  }

  get slide() {
    return this.snapshot.slides[this.slideIndex];
  }

  get selectedShapes() {
    return this.selection.map((id) => this.slide.shapes.find((shape) => shape.id === id)).filter(Boolean);
  }

  frame(index = this.slideIndex) {
    return this.deck.frame(index);
  }

  pageRect() {
    const frame = this.frame();
    return { x: 0, y: 0, w: frame.width, h: frame.height };
  }

  slideVersion(id) {
    return `${this.generation}:${this.slideVersions.get(id) ?? 0}`;
  }

  // ---- 修改的唯一入口 --------------------------------------------------------------

  // boundary=false:拖动和连续打字,归到同一步撤销。allSlides:增删页这类会影响所有页的修改。
  change(apply, { boundary = true, allSlides = false } = {}) {
    if (!this.editable) return false;
    const { handle } = this.deck;
    try {
      if (boundary) handle.addUndoBoundary();
      apply(handle);
      if (boundary) handle.addUndoBoundary();
      this.error = '';
    } catch (error) {
      this.error = slideErrorMessage(error);
      this.refreshSnapshot(allSlides);
      this.emit();
      return false;
    }
    this.refreshSnapshot(allSlides);
    this.markDirty();
    this.emit();
    return true;
  }

  refreshSnapshot(allSlides) {
    const currentId = this.slide?.id;
    this.snapshot = this.deck.handle.snapshot();
    const bump = (id) => this.slideVersions.set(id, (this.slideVersions.get(id) ?? 0) + 1);
    if (allSlides) {
      this.deck.invalidate();
      this.snapshot.slides.forEach((slide) => bump(slide.id));
      const index = this.snapshot.slides.findIndex((slide) => slide.id === currentId);
      this.slideIndex = index >= 0 ? index : Math.max(0, Math.min(this.slideIndex, this.snapshot.slides.length - 1));
    } else {
      this.deck.invalidate(this.slideIndex);
      bump(currentId);
    }
    this.selection = this.selection.filter((id) => this.slide.shapes.some((shape) => shape.id === id));
  }

  get canUndo() {
    return this.editable && !this.review && !this.restoring && (this.deck.handle.canUndo() || this.earlier.length > 0);
  }

  get canRedo() {
    return this.editable && !this.review && !this.restoring && (this.deck.handle.canRedo() || this.later.length > 0);
  }

  rememberVersion(bytes) {
    this.later = [];
    if (!bytes || bytes.length > MAX_VERSION_BYTES) {
      this.earlier = []; // 中间缺一版,再往前退就跳过了它
      return;
    }
    this.earlier = [...this.earlier, bytes].slice(-MAX_VERSIONS);
  }

  // 整份换回另一个版本。照常带着版本号存:期间文件又变了就不换。
  async restoreVersion(from, to) {
    this.restoring = true;
    this.finishTextEdit();
    this.emit();
    try {
      await this.save();
      if (this.dirty || this.conflict || this.disposed) return;
      const bytes = this[from].at(-1);
      const { revision } = await this.api.saveSlides(this.cwd, this.path, this.revision, bytes);
      this[from] = this[from].slice(0, -1);
      this[to] = [...this[to], this.diskBytes];
      this.revision = revision;
      await this.load({ keepPlace: true });
    } catch (error) {
      if (error?.status !== 409) this.error = error?.body?.detail || slideErrorMessage(error);
    } finally {
      this.restoring = false;
      this.emit();
    }
  }

  undo() {
    this.travel('undo');
  }

  redo() {
    this.travel('redo');
  }

  travel(direction) {
    const { handle } = this.deck;
    handle.addUndoBoundary();
    if (!(direction === 'undo' ? this.canUndo : this.canRedo)) return;
    if (!(direction === 'undo' ? handle.canUndo() : handle.canRedo())) {
      this.restoreVersion(...(direction === 'undo' ? ['earlier', 'later'] : ['later', 'earlier']));
      return;
    }
    const before = this.snapshot;
    handle[direction]();
    this.refreshSnapshot(true);
    // 撤销的是别的页上的修改时跳过去,让人看得见撤了什么。
    if (this.snapshot.slides.length === before.slides.length) {
      const touched = this.snapshot.slides.findIndex((slide, i) => JSON.stringify(slide) !== JSON.stringify(before.slides[i]));
      if (touched >= 0 && touched !== this.slideIndex) {
        this.slideIndex = touched;
        this.selection = [];
        this.editing = null;
      }
    }
    if (this.editing) {
      const story = this.story(this.editing.storyId);
      const length = story ? storyText(story).length : 0;
      this.editing = story
        ? { ...this.editing, anchor: Math.min(this.editing.anchor, length), focus: Math.min(this.editing.focus, length) }
        : null;
    }
    this.markDirty({ keepLater: true });
    this.emit();
  }

  // ---- 保存 ----------------------------------------------------------------------

  markDirty({ keepLater = false } = {}) {
    if (!keepLater) this.later = [];
    this.dirty = true;
    this.saveState = 'saving';
    this.scheduleSave(SAVE_DELAY_MS);
  }

  scheduleSave(delay) {
    clearTimeout(this.saveTimer);
    if (!this.conflict) this.saveTimer = setTimeout(() => this.save(), delay);
  }

  // 同一时刻只有一次保存在路上;期间又改了就接着再存一次。返回时已经没有待存的内容(或存不上)。
  save() {
    clearTimeout(this.saveTimer);
    this.saving ??= this.runSaves().finally(() => { this.saving = null; });
    return this.saving;
  }

  async runSaves() {
    while (this.dirty && !this.conflict && !this.disposed) {
      this.dirty = false;
      try {
        const bytes = this.deck.handle.save();
        const { revision } = await this.api.saveSlides(this.cwd, this.path, this.revision, bytes);
        this.revision = revision;
        this.diskBytes = bytes;
        this.saveState = this.dirty ? 'saving' : 'saved';
      } catch (error) {
        this.dirty = true;
        if (error?.status === 409) {
          this.conflict = error.body?.revision || 'changed';
          this.saveState = 'failed';
        } else if (error?.status === 423) {
          this.saveState = 'busy'; // 别的程序开着这个文件,过一会再试
          this.scheduleSave(RETRY_DELAY_MS);
        } else {
          this.saveState = 'failed';
          this.error = error?.body?.detail || error?.body?.error || slideErrorMessage(error);
        }
        this.emit();
        return;
      }
      this.emit();
    }
  }

  // 文件在别处变了:没有自己的修改就直接读新的,有就停下来让用户选。
  noticeRevision(revision) {
    if (!revision || revision === this.revision || this.status !== 'ready' || this.saving || this.restoring) return;
    if (this.dirty || this.editing || this.review) {
      if (this.conflict === revision) return;
      clearTimeout(this.saveTimer);
      this.conflict = revision;
      this.emit();
    } else {
      this.load({ keepPlace: true });
    }
  }

  async checkRevision() {
    if (this.status !== 'ready' || this.saving || this.checking || this.restoring) return;
    this.checking = true;
    const asked = this.revision;
    try {
      const { revision } = await this.api.slidesRevision(this.cwd, this.path);
      // 问的这会儿自己刚存过,答案说的是存之前的文件,不算别处改的。
      if (this.revision === asked) this.noticeRevision(revision);
    } catch {
      // 文件暂时读不到(被删、正在写)时不打断编辑,下一轮再看。
    } finally {
      this.checking = false;
    }
  }

  keepMine() {
    this.revision = this.conflict;
    this.conflict = '';
    this.dirty = true;
    this.save();
    this.emit();
  }

  takeTheirs() {
    this.load({ keepPlace: true });
  }

  // ---- 页面 ----------------------------------------------------------------------

  goTo(index) {
    if (index < 0 || index >= this.snapshot.slides.length || index === this.slideIndex) return;
    this.finishTextEdit();
    this.slideIndex = index;
    this.selection = [];
    this.emit();
  }

  newSlide() {
    const at = this.slideIndex + 1;
    const layout = this.slide.layoutPartPath ?? undefined;
    if (this.change((h) => h.insertSlide(at, layout), { allSlides: true })) this.goTo(at);
  }

  duplicateSlide(index = this.slideIndex) {
    const { id } = this.snapshot.slides[index];
    if (this.change((h) => h.duplicateSlide(id, index + 1), { allSlides: true })) this.goTo(index + 1);
  }

  deleteSlide(index = this.slideIndex) {
    if (this.snapshot.slides.length < 2) return;
    const { id } = this.snapshot.slides[index];
    this.selection = [];
    this.editing = null;
    this.change((h) => h.deleteSlide(id), { allSlides: true });
  }

  moveSlide(from, to) {
    if (from === to) return;
    const { id } = this.snapshot.slides[from];
    if (!this.change((h) => h.moveSlide(id, to), { allSlides: true })) return;
    this.slideIndex = this.snapshot.slides.findIndex((slide) => slide.id === id);
    this.emit();
  }

  setNotes(text) {
    this.change((h) => h.setSlideNotes(this.slide.id, text), { boundary: false });
  }

  // ---- 选中与形状 ------------------------------------------------------------------

  select(ids) {
    this.finishTextEdit();
    this.selection = ids;
    this.error = '';
    this.emit();
  }

  // 点到组合里的形状时,选中的是最外层的组合。
  topShapeId(id) {
    const contains = (shape) => shape.id === id || shape.children.some(contains);
    return this.slide.shapes.find(contains)?.id ?? id;
  }

  setRects(items, options) {
    const slideId = this.slide.id;
    return this.change((h) => items.forEach(([id, rect]) => h.setShapeRect(slideId, id, toEmuRect(rect))), options);
  }

  selectedRects() {
    return this.selectedShapes.map((shape) => [shape.id, shapeRect(shape)]);
  }

  nudge(dx, dy) {
    this.setRects(this.selectedRects().map(([id, rect]) => [id, { ...rect, x: rect.x + dx, y: rect.y + dy }]));
  }

  alignSelection(kind) {
    const next = alignRects(this.selectedRects(), kind, this.pageRect());
    if (next.length) this.setRects(next);
  }

  eachSelected(apply) {
    const slideId = this.slide.id;
    const ids = [...this.selection];
    return this.change((h) => ids.forEach((id) => apply(h, slideId, id)));
  }

  removeSelection() {
    this.eachSelected((h, slideId, id) => h.removeShape(slideId, id));
  }

  reorderSelection(where) {
    this.eachSelected((h, slideId, id) => h[ORDER_METHODS[where]](slideId, id));
  }

  setFill(color) {
    this.eachSelected((h, slideId, id) => h.setShapeFill(slideId, id, color));
  }

  setStroke(stroke) {
    this.eachSelected((h, slideId, id) => h.setShapeStroke(slideId, id, stroke));
  }

  centered(w, h) {
    const page = this.pageRect();
    return { x: (page.w - w) / 2, y: (page.h - h) / 2, w, h };
  }

  // 插入的内容默认一个接一个错开,不会叠在上一个正上方。
  insertionRect(w, h) {
    const rect = this.centered(w, h);
    const taken = this.slide.shapes.map(shapeRect);
    while (taken.some((other) => Math.abs(other.x - rect.x) < 2 && Math.abs(other.y - rect.y) < 2)) {
      rect.x += 20;
      rect.y += 20;
    }
    return rect;
  }

  insertTextBox(text) {
    let id = '';
    const draft = { name: 'Text Box', rect: toEmuRect(this.insertionRect(400, 60)), text, style: { fontSizePt: 24 } };
    if (!this.change((h) => { id = h.addTextBox(this.slide.id, draft).shapeId; })) return;
    this.selection = [id];
    this.startTextEdit(id, null, { selectAll: true });
  }

  insertShape(geometry) {
    let id = '';
    const draft = { name: 'Shape', geometry, rect: toEmuRect(this.insertionRect(180, 140)), fill: '#2563EB' };
    if (this.change((h) => { id = h.addShape(this.slide.id, draft).shapeId; })) this.select([id]);
  }

  insertPicture({ name, contentType, base64, width, height }) {
    const page = this.pageRect();
    const scale = Math.min(1, page.w * 0.6 / width, page.h * 0.6 / height);
    let id = '';
    const draft = {
      name, contentType, mediaBase64: base64, rect: toEmuRect(this.insertionRect(width * scale, height * scale)),
    };
    if (this.change((h) => { id = h.addPicture(this.slide.id, draft).shapeId; })) this.select([id]);
  }

  // ---- 改字 ----------------------------------------------------------------------

  story(id) {
    const search = (shapes) => {
      for (const shape of shapes) {
        const found = shape.textStories.find((story) => story.id === id) ?? search(shape.children);
        if (found) return found;
      }
      return null;
    };
    return search(this.slide.shapes);
  }

  textOf(storyId) {
    return storyText(this.story(storyId));
  }

  // hit 是点中的位置 { storyId, position };没有就把光标放到最后,selectAll 时全选。
  startTextEdit(shapeId, hit = null, { selectAll = false } = {}) {
    if (!this.editable) return false;
    const box = textBoxesOf(this.frame())
      .find((item) => (hit ? item.storyId === hit.storyId : item.shapeId === shapeId));
    if (!box) return false;
    const length = this.textOf(box.storyId).length;
    this.deck.handle.addUndoBoundary();
    this.selection = [this.topShapeId(shapeId)];
    this.editing = {
      storyId: box.storyId,
      anchor: selectAll ? 0 : hit?.position ?? length,
      focus: hit?.position ?? length,
    };
    this.pendingStyle = null;
    this.emit();
    return true;
  }

  finishTextEdit() {
    if (!this.editing) return;
    this.deck.handle.addUndoBoundary();
    this.editing = null;
    this.pendingStyle = null;
  }

  endTextEdit() {
    this.finishTextEdit();
    this.emit();
  }

  moveCaret(position, extend = false) {
    const focus = Math.max(0, Math.min(this.textOf(this.editing.storyId).length, position));
    this.editing = { ...this.editing, focus, anchor: extend ? this.editing.anchor : focus };
    this.pendingStyle = null;
    this.emit();
  }

  selectText(anchor, focus) {
    this.editing = { ...this.editing, anchor, focus };
    this.pendingStyle = null;
    this.emit();
  }

  // 用 text 换掉选区。连续打字一秒内算一步撤销;composing 时保持「正在组字」的那段为选区。
  typeText(text, { composing = false } = {}) {
    const { storyId, anchor, focus } = this.editing;
    const from = Math.min(anchor, focus);
    const to = Math.max(anchor, focus);
    const now = Date.now();
    if (!composing && now - (this.lastTypedAt ?? 0) > TYPING_MERGE_MS) this.deck.handle.addUndoBoundary();
    this.lastTypedAt = now;
    const style = this.pendingStyle ?? undefined;
    let at = from;
    const done = this.change((h) => {
      if (to > from) {
        const plan = planDelete(h.story(storyId), from, to);
        if (plan.kind === 'range') h.deleteText(storyId, from, to);
        else h.setStoryParagraphs(storyId, plan.paragraphs);
      }
      text.replace(/\r\n?/g, '\n').split('\n').forEach((line, i) => {
        if (i) {
          h.insertParagraphBreak(storyId, at);
          at += 1;
        }
        if (line) {
          h.insertText(storyId, at, line, style);
          at += line.length;
        }
      });
    }, { boundary: false });
    if (!done) return;
    this.editing = { storyId, anchor: composing ? from : at, focus: at };
    this.emit();
  }

  eraseText(direction, { word = false } = {}) {
    const { storyId, anchor, focus } = this.editing;
    if (anchor === focus) {
      const text = this.textOf(storyId);
      const to = word ? stepWord(text, focus, direction) : stepCharacter(text, focus, direction);
      if (to === focus) return;
      this.editing = { ...this.editing, anchor: to };
    }
    this.typeText('');
  }

  // 正在改字时是选区,否则是选中形状里的全部文字(含组合里面的)。
  textRanges() {
    if (this.editing) {
      const { storyId, anchor, focus } = this.editing;
      return [[storyId, Math.min(anchor, focus), Math.max(anchor, focus)]];
    }
    const ranges = [];
    const collect = (shape) => {
      shape.textStories.forEach((story) => ranges.push([story.id, 0, storyText(story).length]));
      shape.children.forEach(collect);
    };
    this.selectedShapes.forEach(collect);
    return ranges;
  }

  textFormat() {
    const ranges = this.textRanges();
    if (!ranges.length) return null;
    const format = describeText(this.frame(), ranges);
    const pending = this.pendingStyle;
    if (!pending) return format;
    return {
      ...format,
      size: pending.fontSizePt ?? format.size,
      bold: pending.bold ?? format.bold,
      italic: pending.italic ?? format.italic,
      underline: pending.underline === undefined ? format.underline : pending.underline !== 'none',
      color: pending.color ?? format.color,
    };
  }

  formatText(patch) {
    if (this.editing && this.editing.anchor === this.editing.focus) {
      this.pendingStyle = { ...this.pendingStyle, ...patch };
      this.emit();
      return;
    }
    const ranges = this.textRanges().filter(([, from, to]) => to > from);
    if (ranges.length) this.change((h) => ranges.forEach(([id, from, to]) => h.formatText(id, from, to, patch)));
  }

  alignText(alignment) {
    const ranges = this.textRanges();
    this.change((h) => ranges.forEach(([id, from, to]) => h.setParagraphAlignment(id, from, to, alignment)));
  }

  // ---- 让 AI 改 --------------------------------------------------------------------

  async askAi(request, sessionId) {
    this.finishTextEdit();
    const { slide } = this;
    const job = this.aiJob = { slideId: slide.id, shapeIds: [...this.selection], request };
    this.error = '';
    this.emit();
    try {
      const { text } = await this.api.suggestSlideEdit({
        session_id: sessionId || undefined,
        slide: describeSlideForAi(slide, this.frame()),
        selected: selectedRefs(slide, job.shapeIds),
        request,
      });
      if (this.aiJob !== job || this.disposed) return;
      const index = this.snapshot.slides.findIndex((item) => item.id === slide.id);
      if (index < 0) throw new Error('这一页已经删掉了');
      // 指令按发出时的内容编号;等待期间这一页又增删过对象,编号就对不上了。
      const now = this.snapshot.slides[index];
      if (now.shapes.map((s) => s.id).join() !== slide.shapes.map((s) => s.id).join()) {
        throw new Error('这一页刚刚又改过,请再试一次');
      }
      const answer = parseAiEdit(text, now);
      if (!answer) throw new Error('AI 的回复格式不对,请再试一次');
      if (!answer.edits.length) throw new Error(answer.note || 'AI 没有给出修改');
      this.deck.handle.addUndoBoundary();
      const proposal = this.deck.handle.propose('acecode', answer.note, answer.edits);
      this.aiJob = null;
      this.slideIndex = index;
      this.selection = [];
      this.review = {
        proposalId: proposal.id,
        slideId: slide.id,
        note: answer.note,
        showAfter: true,
        frame: correctGradients(this.deck.handle.layoutProposalSlide(proposal.id, index)),
        diff: this.deck.handle.layoutProposalDiffSlide(proposal.id, index),
      };
    } catch (error) {
      if (this.aiJob !== job) return;
      this.aiJob = null;
      this.error = error?.body?.error || slideErrorMessage(error);
    }
    this.emit();
  }

  cancelAi() {
    this.aiJob = null;
    this.emit();
  }

  showReview(after) {
    this.review = { ...this.review, showAfter: after };
    this.emit();
  }

  settleReview(accept) {
    const { proposalId } = this.review;
    const { handle } = this.deck;
    this.review = null;
    if (!accept) {
      handle.rejectProposal(proposalId);
      this.emit();
      return;
    }
    const done = this.change((h) => h.acceptProposal(proposalId), { allSlides: true });
    if (!done) {
      handle.rejectProposal(proposalId);
      this.error = '这处内容刚刚又改过,请让 AI 重新改一次';
      this.emit();
    }
  }

  selectionBounds() {
    const rects = this.selectedRects().map(([, rect]) => rect);
    return rects.length ? unionRects(rects) : null;
  }

  dispose() {
    this.disposed = true;
    clearTimeout(this.saveTimer);
    this.deck?.dispose();
    this.deck = null;
    this.listeners.clear();
  }
}
