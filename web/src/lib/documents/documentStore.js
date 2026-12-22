// 一份打开着的 Word 或 Excel:内容、版本号、在别处变了没有。界面只读它的状态。
//
// - 文件在别处(AI、Office)变了就自动换成新内容;用户有输入了还没保存的内容时不换,只记下 outdated。
// - 新内容先解析好再换上。别的程序正写到一半时解析不了,旧内容留着,下一轮再试。
// - 页签切走时界面会卸载,这个对象不跟着销毁(见 openDocuments.js)。
const MAX_BROKEN_READS = 3;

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
  constructor(api, cwd, path, { prepare }) {
    this.api = api;
    this.cwd = cwd;
    this.path = path;
    this.prepare = prepare;
    this.listeners = new Set();
    this.version = 0;
    this.status = 'loading'; // loading | ready | error
    this.loadError = null;
    this.content = null;
    this.editable = false;
    this.revision = '';
    this.generation = 0; // 每换一次内容加一
    this.revisions = new Set(); // 上次别处改过之后,自己这边经历过的版本
    this.drafting = false; // 有输入了还没保存的内容
    this.outdated = false; // 文件在别处变了,因为 drafting 没有换上
    this.brokenReads = 0;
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

  // known:已经问到的版本号,读取本身失败时用它判断是不是还在同一份坏文件上。
  async load(known = '') {
    const token = this.loadToken = {};
    let revision = known;
    try {
      const file = await readFile(this.api, this.cwd, this.path);
      revision = file.revision;
      const content = await this.prepare(file);
      if (this.loadToken !== token || this.disposed) return;
      if (this.drafting) { // 读的这会儿用户开始输入了
        this.outdated = true;
      } else {
        this.adopt(file, content);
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

  adopt(file, content) {
    this.content = content;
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
    if (this.checking || this.status === 'loading' || (this.status === 'ready' && !this.revision)) return;
    this.checking = true;
    const asked = this.revision;
    try {
      const { revision } = await this.api.documentRevision(this.cwd, this.path);
      // 问的这会儿自己刚换过内容,答案说的是之前的文件。
      if (!revision || this.disposed || this.revision !== asked) return;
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

  // 输入开始和结束(保存或放弃)时调用。结束后补上期间别处的修改。
  setDrafting(drafting) {
    if (this.drafting === drafting) return;
    this.drafting = drafting;
    if (!drafting && this.outdated) void this.load();
    this.emit();
  }

  dispose() {
    this.disposed = true;
    this.listeners.clear();
  }
}
