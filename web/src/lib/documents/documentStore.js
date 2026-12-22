// 一份打开着的 Word 或 Excel:内容、批注、版本号、在别处变了没有。界面只读它的状态,修改也从这里存盘。
//
// - 文件在别处(AI、Office)变了就自动换成新内容;用户有输入了还没保存的内容时不换,只记下 outdated。
// - 新内容先解析好再换上。别的程序正写到一半时解析不了,旧内容留着,下一轮再试。
// - 页签切走时界面会卸载,这个对象不跟着销毁(见 openDocuments.js)。正在写的批注因此也放在这里。
// - 撤销历史在后台(document_history.hpp),这里只知道现在能不能撤销、重做。
const MAX_BROKEN_READS = 3;
export const NEW_COMMENT = 'new';

// 存盘不成功的原因,交给界面换成文字。detail 是后台给的英文说明。
function editProblem(error) {
  const { error: reason, detail = '' } = error?.body && typeof error.body === 'object' ? error.body : {};
  const codes = { 'file changed': 'changed', 'changed since': 'superseded', 'nothing to undo': 'empty', 'file is in use': 'busy' };
  return { code: codes[reason] || 'failed', detail };
}

// 网页比后台新时还没有这个接口:照旧读整个文件,能看,没有编号也不会自动更新。
async function readFile(api, cwd, path) {
  try {
    return await api.readDocument(cwd, path);
  } catch (error) {
    if (error?.status !== 404 || error.body?.error === 'not found') throw error;
    return { blob: await api.readFileBlob(cwd, path), revision: '', editable: false, prefix: '' };
  }
}

export class DocumentStore {
  // prepare(file) 把读到的文件变成能直接画的内容,读不懂就抛错。
  // relocate(content, draft) 在新内容里重新找到正在写的批注指的地方,找不到返回 null。
  constructor(api, cwd, path, { prepare, relocate = (_, draft) => draft }) {
    this.api = api;
    this.cwd = cwd;
    this.path = path;
    this.prepare = prepare;
    this.relocate = relocate;
    this.listeners = new Set();
    this.version = 0;
    this.status = 'loading'; // loading | ready | error
    this.loadError = null;
    this.content = null;
    this.editable = false;
    this.revision = '';
    this.generation = 0; // 每换一次内容加一
    this.revisions = new Set(); // 上次别处改过之后,自己这边经历过的版本
    this.comments = [];
    this.commentsHidden = false;
    this.canUndo = false;
    this.canRedo = false;
    // 正在写的批注。键是 NEW_COMMENT(新建)或批注的 id(回复、改备注);值是 { edit, text, problem, … }。
    this.drafts = new Map();
    this.queue = Promise.resolve();
    this.typing = false; // 单元格、段落里有输入了还没保存的内容
    this.saving = false;
    this.outdated = false; // 文件在别处变了,因为 drafting 没有换上
    this.brokenReads = 0;
  }

  subscribe = (listener) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  getVersion = () => this.version;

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
    let revision = known;
    try {
      const file = await readFile(this.api, this.cwd, this.path);
      revision = file.revision;
      const [content, notes] = await Promise.all([this.prepare(file), this.readComments()]);
      if (this.loadToken !== token || this.disposed) return;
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

  // 单元格、段落里的输入开始和结束(保存或放弃)时调用。
  setTyping(typing) {
    if (this.typing === typing) return;
    this.typing = typing;
    this.inputChanged();
  }

  // 没有未保存的内容了,就补上期间别处的修改。
  inputChanged() {
    if (this.outdated && !this.drafting && !this.saving) void this.load();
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
    const problem = await this.edit([{ ...draft.edit, text: draft.text.trim() }], () => this.drafts.delete(key));
    const kept = problem && this.drafts.get(key);
    if (kept && !kept.lost) {
      this.drafts.set(key, { ...kept, problem });
      this.emit();
    }
  }

  // ---- 修改 --------------------------------------------------------------------

  // 执行一组指令并存盘。成功返回 null,否则返回原因;文件一个字节不变。
  edit(edits, onSaved) {
    return this.change(() => this.api.editDocument(this.cwd, this.path, this.revision, edits), onSaved);
  }

  undo() { return this.change(() => this.api.undoDocument(this.cwd, this.path, false)); }

  redo() { return this.change(() => this.api.undoDocument(this.cwd, this.path, true)); }

  // 一次做一件:连按几下 Ctrl+Z 就依次退几步。
  change(request, onSaved) {
    const done = this.queue.then(() => this.perform(request, onSaved));
    this.queue = done;
    return done;
  }

  async perform(request, onSaved) {
    this.saving = true;
    this.emit();
    let problem = null;
    try {
      const done = await request();
      this.canUndo = done.undo;
      this.canRedo = done.redo;
      if (done.comments_only && done.base === this.revision) {
        // 正文没变:不重画,只换批注。
        this.revision = done.revision;
        this.revisions.add(done.revision);
        this.adoptComments(await this.readComments());
      } else {
        await this.load(done.revision, { own: true });
      }
      onSaved?.();
    } catch (error) {
      problem = editProblem(error);
      // 在别处改过:先换成新内容,用户看过位置再存一次。
      if (problem.code === 'changed') await this.load('', { own: true });
      if (problem.code === 'superseded' || problem.code === 'empty') this.adoptComments(await this.readComments());
    }
    this.saving = false;
    this.inputChanged();
    return problem;
  }

  dispose() {
    this.disposed = true;
    this.listeners.clear();
  }
}
