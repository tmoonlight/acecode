// 一份打开着的 Word 或 Excel:内容、批注、版本号、在别处变了没有。界面只读它的状态,修改也从这里存盘。
//
// - 文件在别处(AI、Office)变了就自动换成新内容;用户有输入了还没保存的内容时不换,只记下 outdated。
// - 新内容先解析好再换上。别的程序正写到一半时解析不了,旧内容留着,下一轮再试。
// - 页签切走时界面会卸载,这个对象不跟着销毁(见 openDocuments.js)。正在写的批注、正在改的格子因此也放在这里。
// - 撤销历史在后台(document_history.hpp),这里只知道现在能不能撤销、重做。
// - 改格子、改段落先显示后保存。保存时文件已被别处改过:要改的地方没变就在新内容上重做,变了就停下来问(conflict)。
// - 文件被 Office 占着时每两秒再试,直到存上或用户放弃(blocked)。
const MAX_BROKEN_READS = 3;
const BUSY_RETRY_MS = 2000;
const HELD_RETRY_MS = 50;
const REDRAW_MS = 300;
export const NEW_COMMENT = 'new';

// 存盘不成功的原因,交给界面换成文字。detail 是后台给的英文说明。
function editProblem(error) {
  const { error: reason, detail = '' } = error?.body && typeof error.body === 'object' ? error.body : {};
  const codes = { 'file changed': 'changed', 'changed since': 'superseded', 'nothing to undo': 'empty', 'file is in use': 'busy' };
  return { code: codes[reason] || 'failed', detail };
}

// 网页比后台新时还没有这个接口:照旧读整个文件,能看,没有编号也不会自动更新。
export async function readFile(api, cwd, path) {
  try {
    return await api.readDocument(cwd, path);
  } catch (error) {
    if (error?.status !== 404 || error.body?.error === 'not found') throw error;
    return { blob: await api.readFileBlob(cwd, path), revision: '', editable: false, prefix: '' };
  }
}

export class DocumentStore {
  // read(api, cwd, path) 读文件。prepare(file) 把它变成能直接画的内容,读不懂就抛错。
  // relocate(content, draft) 在新内容里重新找到正在写的批注指的地方,找不到返回 null。
  // relocateInput(content, input, typing) 对打开着的输入框做同样的事;typing 是里面有没保存的内容。
  // patch(content, done, op) 自己的修改存上了,把动过的地方就地换上;要整份重画时返回 false。
  // commit(content, input) 把输入变成一次修改(见 save),没什么可存时返回 null。
  constructor(api, cwd, path, { read = readFile, prepare, relocate = (_, draft) => draft, relocateInput = (_, input, typing) => (typing ? input : null), patch = () => false, commit = () => null }) {
    this.api = api;
    this.cwd = cwd;
    this.path = path;
    this.read = read;
    this.prepare = prepare;
    this.relocate = relocate;
    this.relocateInput = relocateInput;
    this.patch = patch;
    this.commit = commit;
    this.listeners = new Set();
    this.version = 0;
    this.status = 'loading'; // loading | ready | error
    this.loadError = null;
    this.content = null;
    this.editable = false;
    this.revision = '';
    this.generation = 0; // 每换一次内容加一
    this.changedAt = 0; // 保存时发现别处改过,换上那份内容之后的 generation
    this.patches = 0; // 每次就地改动加一
    this.revisions = new Set(); // 上次别处改过之后,自己这边经历过的版本
    this.comments = [];
    this.commentsHidden = false;
    this.canUndo = false;
    this.canRedo = false;
    // 正在写的批注。键是 NEW_COMMENT(新建)或批注的 id(回复、改备注);值是 { edit, text, problem, … }。
    this.drafts = new Map();
    this.queue = Promise.resolve();
    this.input = null; // 打开着的单元格或段落输入框:{ text, original, problem, … }
    this.saving = false;
    this.blocked = false; // 文件被占用,正在等
    this.conflict = null; // 同一处被别处改过,等用户选:{ place, theirs, choose(keepMine) }
    this.asking = Promise.resolve();
    this.held = null; // 界面给的 (own) => boolean:用户正按着鼠标、正在组字时返回 true,这会儿不换内容
    this.outdated = false; // 文件在别处变了,因为 drafting 没有换上
    this.brokenReads = 0;
  }

  subscribe = (listener) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  getVersion = () => this.version;

  // 单元格、段落里有输入了还没保存的内容。
  get typing() { return !!this.input && this.input.text !== this.input.original; }

  // 有输入了还没保存的内容。
  get drafting() { return this.typing || [...this.drafts.values()].some((draft) => draft.text.trim()); }

  get dirty() { return this.drafting; } // 有没存的内容时不丢掉这份文档(openDocuments.js)

  emit() {
    this.version += 1;
    this.listeners.forEach((listener) => listener());
  }

  // 批注单独读。读不到时(后台比网页旧、批注部件坏了)照样能看文件。
  async readComments() {
    try {
      const notes = await this.api.documentComments(this.cwd, this.path);
      return Array.isArray(notes?.comments) ? notes : null;
    } catch {
      return null;
    }
  }

  adoptComments(notes) {
    if (!notes) return;
    this.comments = notes.comments;
    this.canUndo = notes.undo;
    this.canRedo = notes.redo;
  }

  // known:已经问到的版本号,读取本身失败时用它判断是不是还在同一份坏文件上。
  // own:自己刚改过或正要存,有没保存的内容也换;写到一半的批注留着,跟到新位置上。
  async load(known = '', { own = false } = {}) {
    const token = this.loadToken = {};
    const shown = this.revision;
    let revision = known;
    try {
      const file = await this.read(this.api, this.cwd, this.path);
      revision = file.revision;
      const [content, notes] = await Promise.all([this.prepare(file), this.readComments()]);
      while (this.held?.(own) && this.loadToken === token && !this.disposed) await new Promise((resolve) => { setTimeout(resolve, HELD_RETRY_MS); });
      if (this.loadToken !== token || this.disposed) return;
      if (!own && (this.saving || this.revision !== shown)) return; // 读的这会儿自己又改了,读到的是旧的
      if (this.drafting && !own) { // 读的这会儿用户开始输入了
        this.outdated = true;
      } else {
        this.adopt(file, content, notes);
      }
    } catch (error) {
      if (this.loadToken !== token || this.disposed) return;
      // 还在写的文件每次看到的都不一样,重新数;同一份内容反复读不了才算坏了。
      this.brokenReads = revision === this.failedRevision ? this.brokenReads + 1 : 1;
      this.failedRevision = revision;
      if (this.status === 'ready' && this.brokenReads < MAX_BROKEN_READS) return;
      this.status = 'error';
      this.loadError = error;
    }
    this.emit();
  }

  adopt(file, content, notes) {
    this.content = content;
    this.adoptComments(notes);
    const draft = this.drafts.get(NEW_COMMENT);
    if (draft) {
      const moved = this.relocate(content, draft);
      this.drafts.set(NEW_COMMENT, moved ?? { ...draft, lost: true, problem: { code: 'lost' } });
    }
    if (this.input) {
      const { input, typing } = this;
      this.input = this.relocateInput(content, input, typing);
      if (!this.input && typing) void this.settle(this.commit(content, input), input);
    }
    this.editable = file.editable;
    this.revisions = new Set([file.revision]);
    this.revision = file.revision;
    this.generation += 1;
    this.status = 'ready';
    this.loadError = null;
    this.outdated = false;
    this.brokenReads = 0;
  }

  // 问一次文件变了没有。看得见的时候每两秒一次,重新打开页签时也问。
  async checkRevision() {
    if (this.checking || this.saving || this.status === 'loading' || (this.status === 'ready' && !this.revision)) return;
    this.checking = true;
    const asked = this.revision;
    try {
      const { revision } = await this.api.documentRevision(this.cwd, this.path);
      // 问的这会儿自己刚换过内容,答案说的是之前的文件。
      if (!revision || this.disposed || this.saving || this.revision !== asked) return;
      if (this.status === 'error' ? revision === this.failedRevision : revision === this.revision) return;
      if (this.drafting) {
        if (!this.outdated) {
          this.outdated = true;
          this.emit();
        }
        return;
      }
      await this.load(revision);
    } catch {
      // 文件暂时读不到(正在替换、被删)时保留现有内容,下一轮再看。
    } finally {
      this.checking = false;
    }
  }

  // ---- 单元格和段落的输入 --------------------------------------------------------

  openInput(input) {
    this.input = { problem: null, ...input };
    this.inputChanged();
  }

  type(text, extra) {
    if (!this.input) return;
    this.input = { ...this.input, ...extra, text, problem: null };
    this.inputChanged();
  }

  dropInput() {
    if (!this.input) return;
    this.input = null;
    this.inputChanged();
  }

  // 保存打开着的输入,没改过就只是关掉。页签切走、预览关掉时也会调用。
  save() {
    const { input } = this;
    if (!input) return Promise.resolve(null);
    const op = this.typing ? this.commit(this.content, input) : null;
    this.input = null;
    if (!op) {
      this.inputChanged();
      return Promise.resolve(null);
    }
    op.input = input;
    return this.apply(op);
  }

  // 执行一次修改,先显示后保存。op:
  //   edits              指令
  //   show(content)      先在页面上改成新的样子
  //   unchanged(content) 文件在别处改过时,要改的地方还是不是原来那样
  //   place、theirs(content) 不是原来那样时,告诉用户哪里、现在是什么
  //   input              存不了时重新打开的输入框
  async apply(op) {
    if (op.show) {
      op.show(this.content);
      op.shownOn = this.content;
      this.patches += 1;
    }
    op.generation = this.generation;
    const problem = await this.change(() => this.api.editDocument(this.cwd, this.path, this.revision, op.edits), { op });
    if (problem && op.show) await this.load('', { own: true }); // 显示的是没存上的样子
    if (!problem || !op.input || this.typing) return problem;
    const input = this.relocateInput(this.content, op.input, true);
    if (!input) return problem;
    this.input = { ...input, problem };
    this.inputChanged();
    return null; // 原因写在输入框旁边了
  }

  // 输入框打开的那会儿原文被别处改了,字还没存:问用户留哪个。
  async settle(op, input) {
    if (!op) return;
    op.input = input;
    if (op.unchanged(this.content) || await this.askUser(op)) await this.apply(op);
  }

  // 没有未保存的内容了,就补上期间别处的修改。只在页面上改过样子的(stale)等输入框关了一会儿,照文件重画一遍。
  inputChanged() {
    const missed = () => this.outdated && !this.drafting;
    const redraw = () => this.content?.stale && !this.input;
    if (!this.saving && !this.refreshing && (missed() || redraw())) {
      this.refreshing = setTimeout(async () => {
        const before = this.revision;
        if (!this.disposed && !this.saving && (missed() || redraw())) await this.load();
        this.refreshing = 0;
        if (this.revision !== before && !this.disposed) this.inputChanged(); // 读的这会儿自己又存过一次
      }, missed() ? 0 : this.redrawMs ?? REDRAW_MS);
    }
    this.emit();
  }

  // ---- 批注 --------------------------------------------------------------------

  showComments(shown) {
    this.commentsHidden = !shown;
    this.emit();
  }

  // 开始写(或接着写)一条。已经写了字再换一处选中时,字留着,只换位置。
  startDraft(key, draft) {
    const text = this.drafts.get(key)?.text || draft.text || '';
    this.drafts.set(key, { ...draft, text, problem: null, focus: {} });
    this.commentsHidden = false;
    this.inputChanged();
  }

  typeDraft(key, text) {
    const draft = this.drafts.get(key);
    if (!draft) return;
    this.drafts.set(key, { ...draft, text });
    this.inputChanged();
  }

  dropDraft(key) {
    if (this.drafts.delete(key)) this.inputChanged();
  }

  // 保存写好的一条。存不了时字留着,原因写在 problem 里。
  async submitDraft(key) {
    const draft = this.drafts.get(key);
    if (!draft?.text.trim() || draft.lost || this.saving) return;
    const problem = await this.edit([{ ...draft.edit, text: draft.text.trim() }], { onSaved: () => this.drafts.delete(key) });
    const kept = problem && this.drafts.get(key);
    if (kept && !kept.lost) {
      this.drafts.set(key, { ...kept, problem });
      this.emit();
    }
  }

  // ---- 修改 --------------------------------------------------------------------

  // 执行一组指令并存盘。成功返回 null,否则返回原因;文件一个字节不变。
  edit(edits, options) {
    return this.change(() => this.api.editDocument(this.cwd, this.path, this.revision, edits), options);
  }

  undo() { return this.change(() => this.api.undoDocument(this.cwd, this.path, false)); }

  redo() { return this.change(() => this.api.undoDocument(this.cwd, this.path, true)); }

  // 一次做一件:连按几下 Ctrl+Z 就依次退几步。
  change(request, options = {}) {
    this.pending = (this.pending || 0) + 1;
    this.saving = true;
    const done = this.queue.then(() => this.perform(request, options));
    this.queue = done;
    this.emit();
    return done;
  }

  async perform(request, { onSaved, op }) {
    let problem = null;
    for (;;) {
      // 排队的时候文件在别处改过:先看要改的地方还是不是原来那样。段落会挪位置(moves),自己重读过也要看。
      if (op?.unchanged && op.generation < (op.moves ? this.generation : this.changedAt) && this.status === 'ready') {
        op.generation = this.generation;
        if (!op.unchanged(this.content) && !await this.askUser(op)) {
          problem = null; // 用户选了用新内容
          break;
        }
      }
      try {
        await this.adoptChange(await request(), op);
        onSaved?.();
        problem = null;
      } catch (error) {
        problem = editProblem(error);
      }
      this.blocked = problem?.code === 'busy';
      if (this.blocked) {
        if (await this.waitForFile()) continue;
        this.blocked = false;
        if (!this.disposed) await this.load('', { own: true });
        problem = null;
      } else if (problem?.code === 'changed') {
        await this.load('', { own: true });
        this.changedAt = this.generation;
        if (this.status === 'ready' && op) continue;
      } else if (problem?.code === 'superseded' || problem?.code === 'empty') {
        this.adoptComments(await this.readComments());
      }
      break;
    }
    this.pending -= 1;
    this.saving = this.pending > 0;
    this.inputChanged();
    return problem;
  }

  // 存上了:能就地换的就地换,别的整份重读。
  async adoptChange(done, op) {
    this.canUndo = done.undo;
    this.canRedo = done.redo;
    const patched = done.base === this.revision && (done.comments_only || this.patch(this.content, done, op?.shownOn === this.content ? op : null));
    if (!patched) {
      await this.load(done.revision, { own: true });
      return;
    }
    this.revision = done.revision;
    this.revisions.add(done.revision);
    if (done.comments_only || this.content.stale) this.adoptComments(await this.readComments()); // 改了字,批注的位置跟着变
    if (!done.comments_only) {
      this.patches += 1;
      this.emit();
    }
  }

  // 等占用文件的程序放开。返回 false 表示用户放弃了这次修改。
  waitForFile() {
    this.emit();
    return new Promise((resolve) => {
      const finish = (again) => {
        clearTimeout(timer);
        this.giveUp = null;
        resolve(again && !this.disposed);
      };
      const timer = setTimeout(finish, this.retryMs ?? BUSY_RETRY_MS, true);
      this.giveUp = () => finish(false);
    });
  }

  // 一次问一处。用户要保留自己的,就让 op 改成现在也做得了的写法(force)。
  askUser(op) {
    const answer = this.asking.then(() => new Promise((resolve) => {
      this.conflict = {
        place: op.place,
        theirs: op.theirs?.(this.content) ?? '',
        choose: (keepMine) => {
          this.conflict = null;
          if (keepMine) {
            op.unchanged(this.content); // 等用户选的这会儿内容可能又换过
            op.force?.(this.content);
          }
          this.emit();
          resolve(keepMine);
        },
      };
      this.emit();
    }));
    this.asking = answer;
    return answer;
  }

  dispose() {
    this.disposed = true;
    this.giveUp?.();
    this.listeners.clear();
  }
}
