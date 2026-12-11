// 一份打开着的 PPT:内容、选中、改字、撤销、自动保存、AI 修改。界面只读它的状态,所有修改都走这里。
//
// - 撤销栈用引擎自己的那一条:拖动、打字、AI 修改都在里面。
// - 自动保存:停手 600 毫秒后整份交给 daemon;磁盘上的文件在别处被改过就停下来问,绝不覆盖。
// - 页签切走时界面会卸载,这个对象不跟着销毁(见 slideDocuments.js),回来时撤销历史还在。
import { alignRects, shapeRect, toEmuRect, unionRects } from './geometry.js';
import { correctGradients, describeText, textBoxesOf } from './frame.js';
import { planDelete, stepCharacter, stepWord, storyText } from './text.js';
import { describeSlideForAi, parseAiEdit, selectedRefs } from './aiEdit.js';
import { editMember, selectedMember } from './actions.js';
import { allShapes, changedSlides } from './versions.js';

const MAX_VERSIONS = 30;
const MAX_VERSION_BYTES = 64 * 1024 * 1024;
// 最近这几版留着引擎对象(连同各自的撤销历史),更早的只留文件内容:一个引擎对象占的内存是文件的十几倍,
// 而且 WebAssembly 的内存只涨不落。
const LIVE_VERSIONS = 2;
const SAVE_DELAY_MS = 600;
const RETRY_DELAY_MS = 5000;
const TYPING_MERGE_MS = 1000;

const ORDER_METHODS = Object.freeze({
  front: 'bringShapeToFront', back: 'sendShapeToBack', forward: 'bringShapeForward', backward: 'sendShapeBackward',
});

export function slideErrorMessage(error) {
  const text = String(error?.message ?? error ?? '');
  if (/merged/i.test(text)) return '有合并单元格的表格不能增删行列';
  if (/(last|only) (row|column)/i.test(text)) return '至少要留一行一列';
  if (/(fill|outline|stroke)/i.test(text) && /(only|support|preset)/i.test(text)) return '这种对象不能改填充或边框';
  return text;
}

// 后台拒绝的原因是写给模型看的英文,常见的几种换成一句话。
function operationError(error) {
  const detail = String(error?.body?.detail || error?.body?.error || '');
  if (/formulas or several sheets/.test(detail)) return '这个图表的数据表里有公式或多张表，请在 PowerPoint 里改';
  if (/linked to another file/.test(detail)) return '这个图表的数据在另一个文件里，请在那里改';
  if (/scatter|several levels|chart type|combines several/.test(detail)) return '这种图表还不能在这里改数据';
  if (/rotated/.test(detail)) return '请先取消旋转再操作';
  if (/cannot be grouped|stored in two variants|cannot be copied|cannot be ungrouped/.test(detail)) return '所选内容里有不支持这个操作的对象';
  if (/not a PNG, JPEG or GIF/.test(detail)) return '这张图片无法插入';
  if (error?.status === 404) return '当前后台版本不支持这个操作，请重启 ACECode';
  return '没有改成，请再试一次';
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
    // 整份换过内容(别处改了文件、交给后台做的修改)时,换之前的那一份,连同它自己的撤销历史。
    // 当前这份的撤销到头之后,接着退回这里的。每项是 { deck, bytes };bytes 是它对应的文件内容。
    this.earlier = [];
    this.later = [];
    this.diskBytes = null;
    this.busy = false; // 正在整份换内容:期间不接受修改
    this.hold = false; // 正在拖动或组字:这时不换内容,等下一次检查
    this.presenting = false; // 正在放映:别处改了文件也等放完再换
    this.outside = null; // 别处刚改过,可以对比前后:{ deck, slides, showBefore }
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

  // keepPlace:留在原来那页,按对象在文件里的编号恢复选中和光标。foreign:是别处改的,给出前后对比。
  async load({ keepPlace = false, foreign = false } = {}) {
    const token = this.loadToken = {};
    try {
      const file = await this.api.readSlides(this.cwd, this.path);
      const deck = await this.openDeck(this.api, file.bytes, file.eastAsianFont);
      this.eastAsianFont = file.eastAsianFont;
      // 读的这会儿又改了东西:不能换掉它,留给保存去合并。
      if (this.loadToken !== token || this.disposed || (foreign && (this.dirty || this.hold || this.presenting))) {
        deck.dispose();
        return;
      }
      const now = this.deck && this.inFile(); // 趁旧的还没释放
      const before = file.revision !== this.revision ? now : null;
      if (before) this.rememberVersion();
      else this.deck?.dispose();
      this.adopt(deck, file, keepPlace);
      if (before && foreign) {
        const slides = changedSlides(before, this.snapshot);
        this.outside = slides.length ? { deck: this.earlier.at(-1)?.deck, slides, showBefore: false } : null;
      }
    } catch (error) {
      if (this.loadToken !== token || this.disposed) return;
      this.status = this.deck ? this.status : 'error';
      this.loadError = error;
      if (this.deck) this.error = slideErrorMessage(error);
    }
    this.emit();
  }

  adopt(deck, file, keepPlace) {
    const place = keepPlace && this.snapshot ? this.describePlace() : null;
    this.deck = deck;
    this.diskBytes = file.bytes;
    this.snapshot = deck.handle.snapshot();
    this.revision = file.revision;
    this.editable = file.editable ?? this.editable;
    this.status = 'ready';
    this.loadError = null;
    this.generation += 1;
    this.slideVersions.clear();
    Object.assign(this, {
      slideIndex: 0, selection: [], editing: null, pendingStyle: null, review: null, aiJob: null, outside: null,
      conflict: '', error: '', saveState: 'saved', dirty: false,
    });
    if (place) this.restorePlace(place);
  }

  // 现在的内容存成文件后的样子:页面的部件名、对象的编号以它为准。顺序与内存里的一致。
  inFile() {
    if (this.fileView?.of !== this.snapshot) {
      const { slides } = this.snapshot;
      const named = new Set(slides.map((slide) => slide.sourcePartPath)).size === slides.length
        && slides.every((slide) => slide.sourcePartPath && allShapes(slide).every((shape) => shape.sourceId));
      this.fileView = { of: this.snapshot, snapshot: named ? this.snapshot : this.deck.savedSnapshot() };
    }
    return this.fileView.snapshot;
  }

  // 当前页的对象在文件里的编号。
  sourceOf(id) {
    const at = allShapes(this.slide).findIndex((shape) => shape.id === id);
    return allShapes(this.inFile().slides[this.slideIndex])[at]?.sourceId ?? 0;
  }

  // 引擎给的编号带着页面位置,重新打开后会变;文件里的编号不变。
  describePlace() {
    const { slide } = this;
    const stories = this.storiesOf(slide);
    const at = this.editing ? stories.findIndex((item) => item.story.id === this.editing.storyId) : -1;
    return {
      part: this.inFile().slides[this.slideIndex].sourcePartPath,
      index: this.slideIndex,
      shapes: this.selection.map((id) => this.sourceOf(id)),
      text: at < 0 ? null : {
        shape: this.sourceOf(stories[at].shape.id),
        nth: stories.slice(0, at).filter((item) => item.shape === stories[at].shape).length,
        anchor: this.editing.anchor,
        focus: this.editing.focus,
      },
    };
  }

  restorePlace({ part, index, shapes, text }) {
    const { slides } = this.snapshot;
    const same = slides.findIndex((slide) => slide.sourcePartPath === part);
    this.slideIndex = same >= 0 ? same : Math.min(index, slides.length - 1);
    if (same < 0) return;
    this.selectSources(shapes);
    const story = text && this.storiesOf(this.slide).filter((item) => item.shape.sourceId === text.shape)[text.nth]?.story;
    if (!story || !this.editable) return;
    const length = storyText(story).length;
    this.editing = { storyId: story.id, anchor: Math.min(text.anchor, length), focus: Math.min(text.focus, length) };
  }

  storiesOf(slide) {
    const out = [];
    const walk = (shape) => {
      shape.textStories.forEach((story) => out.push({ shape, story }));
      shape.children.forEach(walk);
    };
    slide.shapes.forEach(walk);
    return out;
  }

  // 按文件里的编号选中;找不到的略过。
  selectSources(ids) {
    this.selection = allShapes(this.slide).filter((shape) => ids.includes(shape.sourceId)).map((shape) => shape.id);
  }

  get slide() {
    return this.snapshot.slides[this.slideIndex];
  }

  get selectedShapes() {
    const shapes = allShapes(this.slide);
    return this.selection.map((id) => shapes.find((shape) => shape.id === id)).filter(Boolean);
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
    if (!this.editable || this.busy) return false;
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

  // 按钮不随 busy 变灰:变灰的按钮会丢掉键盘焦点,接下来的快捷键就到不了编辑器。
  get canUndo() {
    return this.editable && !this.review && (this.deck.handle.canUndo() || this.earlier.length > 0);
  }

  get canRedo() {
    return this.editable && !this.review && (this.deck.handle.canRedo() || this.later.length > 0);
  }

  rememberVersion() {
    this.forgetLater();
    this.earlier.push({ deck: this.deck, bytes: this.dirty ? null : this.diskBytes });
    this.shelve('earlier');
    const size = () => this.earlier.reduce((sum, item) => sum + (item.bytes?.length ?? this.diskBytes.length), 0);
    while (this.earlier.length > 1 && (this.earlier.length > MAX_VERSIONS || size() > MAX_VERSION_BYTES)) this.earlier.shift().deck?.dispose();
  }

  // 较早的版本放下引擎对象,只留文件内容。它自己的撤销历史只留「撤到头」的样子,作为更早的一版。
  shelve(stack) {
    const live = this[stack].filter((item) => item.deck);
    for (const item of live.slice(0, Math.max(0, live.length - LIVE_VERSIONS))) {
      const { handle } = item.deck;
      const bytes = item.bytes ?? handle.save();
      let start = null;
      if (stack === 'earlier' && handle.canUndo()) {
        while (handle.canUndo()) handle.undo();
        start = handle.save();
      }
      item.deck.dispose();
      const at = this[stack].indexOf(item);
      this[stack].splice(at, 1, ...(start ? [{ deck: null, bytes: start }] : []), { deck: null, bytes });
    }
  }

  forgetLater() {
    this.later.forEach((item) => item.deck?.dispose());
    this.later = [];
  }

  // 整份换回另一个版本。照常带着版本号存:期间文件又变了就不换。
  async restoreVersion(from, to) {
    await this.exclusively(async () => {
      const item = this[from].at(-1);
      const bytes = item.bytes ?? item.deck.handle.save();
      item.deck ??= await this.openDeck(this.api, bytes, this.eastAsianFont);
      const { revision } = await this.api.saveSlides(this.cwd, this.path, this.revision, bytes);
      this[from].pop();
      this[to].push({ deck: this.deck, bytes: this.diskBytes });
      this.shelve(to);
      this.adopt(item.deck, { bytes, revision }, true);
    });
  }

  // 先把手上的改动存好,再独占着做一件会整份换内容的事。做成返回 true。
  async exclusively(work) {
    if (this.busy || !this.editable || this.review) return false;
    this.busy = true;
    this.finishTextEdit();
    this.emit();
    try {
      await this.save();
      if (this.dirty || this.conflict || this.disposed) return false;
      await work();
      return true;
    } catch (error) {
      if (error?.status === 409) return false; // 文件又变了,下一次检查会读到新的
      this.error = error?.status === 423 ? '文件被其他程序占用，请先关闭它' : operationError(error);
      return false;
    } finally {
      this.busy = false;
      this.emit();
    }
  }

  // 引擎做不了的修改交给后台:指令与对话里的 pptx_edit 相同。改完选中新加的对象,没有就保持原来的选中。
  // edits 里的页码从 1 数,对象用当前页上的 id(存好之后换成文件里的编号)。
  applyEdits(edits) {
    return this.remotely(() => this.api.editSlides(this.cwd, this.path, this.revision, edits.map((edit) => ({
      ...edit,
      ...(edit.shape && { shape: this.sourceOf(edit.shape) }),
      ...(edit.shapes && { shapes: edit.shapes.map((id) => this.sourceOf(id)) }),
    }))));
  }

  remotely(send) {
    return this.exclusively(async () => {
      const { shapes } = await send();
      await this.load({ keepPlace: true });
      if (shapes?.length) this.selectSources(shapes);
    });
  }

  undo() {
    this.travel('undo');
  }

  redo() {
    this.travel('redo');
  }

  travel(direction) {
    if (this.busy) return;
    const { handle } = this.deck;
    handle.addUndoBoundary();
    if (!(direction === 'undo' ? this.canUndo : this.canRedo)) return;
    if (!(direction === 'undo' ? handle.canUndo() : handle.canRedo())) {
      void this.restoreVersion(...(direction === 'undo' ? ['earlier', 'later'] : ['later', 'earlier']));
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
    if (!keepLater) this.forgetLater();
    this.outside = null;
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
      let bytes;
      try {
        bytes = this.deck.handle.save();
        const { revision } = await this.api.saveSlides(this.cwd, this.path, this.revision, bytes);
        this.revision = revision;
        this.diskBytes = bytes;
        this.saveState = this.dirty ? 'saving' : 'saved';
      } catch (error) {
        if (bytes && error?.status === 409 && await this.merge(bytes)) continue;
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

  // 文件同时在别处改过:改的不是同一处就由后台合并存盘,再换上合并后的内容。
  // 等的时候又改了也没关系:版本号还是旧的,下一轮保存会带着新的改动再合并一次。
  async merge(bytes) {
    try {
      await this.api.mergeSlides(this.cwd, this.path, this.diskBytes, bytes);
    } catch {
      return false;
    }
    this.diskBytes = bytes;
    if (!this.dirty) await this.load({ keepPlace: true, foreign: true });
    return true;
  }

  // 文件在别处变了:没有自己的修改就直接读新的,有就合并;合不了才停下来让用户选。
  noticeRevision(revision) {
    if (!revision || revision === this.revision || this.status !== 'ready' || this.saving || this.busy || this.review || this.hold || this.presenting) return;
    if (this.dirty) void this.save(); // 存的时候发现变了,就走合并
    else void this.load({ keepPlace: true, foreign: true });
  }

  async checkRevision() {
    if (this.status !== 'ready' || this.saving || this.checking || this.busy) return;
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
    void this.load({ keepPlace: true });
  }

  // ---- 别处刚改过的前后对比 ----------------------------------------------------------

  showOutside(before) {
    this.outside = { ...this.outside, showBefore: before };
    const part = this.outside.slides.find((item) => item.index === this.slideIndex) ? null : this.outside.slides[0];
    if (part) this.slideIndex = part.index;
    this.selection = [];
    this.emit();
  }

  dismissOutside() {
    this.outside = null;
    this.emit();
  }

  revertOutside() {
    this.outside = null;
    this.undo();
  }

  // 画布该画哪一份:平时是当前内容,看「修改前」时是换之前的那份里对应的一页(原来没有这一页就是空)。
  view() {
    if (this.review?.slideId === this.slide.id && this.review.showAfter) return { deck: this.deck, frame: this.review.frame };
    if (this.outside?.showBefore) {
      const item = this.outside.slides.find((slide) => slide.index === this.slideIndex);
      if (item) return { deck: this.outside.deck, frame: item.before < 0 ? null : this.outside.deck.frame(item.before) };
    }
    return { deck: this.deck, frame: this.frame() };
  }

  // ---- 页面 ----------------------------------------------------------------------

  goTo(index) {
    if (index < 0 || index >= this.snapshot.slides.length || index === this.slideIndex) return;
    this.finishTextEdit();
    this.slideIndex = index;
    this.selection = [];
    this.emit();
  }

  // 由后台按版式新建,带着占位符;引擎自己加的页是空的,只在后台做不了时用(文件被别的程序占着、特殊格式)。
  // 没指定版式时跟着当前页(封面后面用内容版式)。
  async newSlide(layout) {
    const at = this.slideIndex + 1;
    const { layoutPartPath } = this.slide;
    if (await this.applyEdits([{ action: 'add_slide', slide: at, ...(layout && { layout }) }])) this.goTo(at);
    else if (!this.conflict && this.change((h) => h.insertSlide(at, layoutPartPath ?? undefined), { allSlides: true })) this.goTo(at);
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

  // 点到组合里的形状时,先选中最外层的组合;组合已经选中(或正选着它的某个成员)时再点,选中点到的成员。
  topShapeId(id) {
    const contains = (shape) => shape.id === id || shape.children.some(contains);
    return this.slide.shapes.find(contains)?.id ?? id;
  }

  setRects(items, options) {
    if (selectedMember(this)) {
      const [[, rect]] = items;
      return editMember(this, { action: 'set_position', x: rect.x, y: rect.y, width: rect.w, height: rect.h });
    }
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
    if (selectedMember(this)) {
      void editMember(this, { action: 'delete_shape' });
      return;
    }
    this.eachSelected((h, slideId, id) => h.removeShape(slideId, id));
  }

  reorderSelection(where) {
    this.eachSelected((h, slideId, id) => h[ORDER_METHODS[where]](slideId, id));
  }

  setFill(color) {
    if (selectedMember(this)) {
      void editMember(this, { action: 'format', fill: color ?? 'none' });
      return;
    }
    this.eachSelected((h, slideId, id) => h.setShapeFill(slideId, id, color));
  }

  setStroke(stroke) {
    if (selectedMember(this)) {
      void editMember(this, {
        action: 'format', ...(stroke.color && { outline: stroke.color }), ...(stroke.widthPt !== undefined && { outline_width: stroke.widthPt }),
      });
      return;
    }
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
      this.aiJob = null;
      this.slideIndex = index;
      this.selection = [];
      this.propose({ slideId: slide.id, note: answer.note, items: answer.items.map((item) => ({ ...item, on: true })) });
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

  // 把勾上的几条放进引擎的提议里,算出改完的样子。一条都不勾时改完和改前一样。
  propose(review) {
    const { handle } = this.deck;
    const index = this.snapshot.slides.findIndex((slide) => slide.id === review.slideId);
    const edits = review.items.filter((item) => item.on).flatMap((item) => item.edits);
    const proposal = edits.length ? handle.propose('acecode', review.note, edits) : null;
    this.review = {
      ...review,
      proposalId: proposal?.id ?? null,
      showAfter: true,
      frame: proposal ? correctGradients(handle.layoutProposalSlide(proposal.id, index)) : this.frame(index),
      diff: proposal ? handle.layoutProposalDiffSlide(proposal.id, index) : { shapeChanges: [] },
    };
  }

  // 单独取舍某一条修改。几条之间有牵连、单独去掉会出错时保持原样。
  toggleReviewItem(position) {
    const { review } = this;
    const items = review.items.map((item, i) => (i === position ? { ...item, on: !item.on } : item));
    try {
      this.propose({ ...review, items });
      if (review.proposalId) this.deck.handle.rejectProposal(review.proposalId);
    } catch {
      this.review = review;
    }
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
    if (!accept || !proposalId) {
      if (proposalId) handle.rejectProposal(proposalId);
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
    [...this.earlier, ...this.later].forEach((item) => item.deck?.dispose());
    this.earlier = [];
    this.later = [];
    this.deck?.dispose();
    this.deck = null;
    this.listeners.clear();
  }
}
