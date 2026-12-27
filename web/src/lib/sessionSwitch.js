// 切换会话时「旧内容直接换成新内容」。
//
// 点开另一个会话时先去取它的记录,主区这段时间继续显示原来的会话(标题、正文、输入框都是
// 原来那个,彼此一致),记录一到就整体换过去。不等的话正文会先被清空,画面上就是一下空白。
// 等待有上限:超过 SESSION_SWITCH_HOLD_MS 还没到就照旧先切过去,由加载提示接手。
// 上限要小于 SessionContentLoading 的提示延迟(160 毫秒),否则提示会先画在旧会话上。

export const SESSION_SWITCH_HOLD_MS = 150;
const PREFETCH_FRESH_MS = 1000;

export function sessionHistoryKey(ref) {
  const sid = ref?.sessionId || ref?.id || '';
  if (!sid) return '';
  return JSON.stringify([
    String(sid),
    String(ref.port || ''),
    String(ref.token || ''),
    String(ref.workspaceHash || ref.workspace_hash || ''),
  ]);
}

// 只记最近一次预取:同一时刻最多有一个「正要打开的会话」。
export function createSessionPrefetch({ now = () => Date.now() } = {}) {
  let slot = null;
  const fresh = (entry) => entry.settledAt === null || now() - entry.settledAt <= PREFETCH_FRESH_MS;
  return {
    start(ref, load) {
      const entry = { key: sessionHistoryKey(ref), promise: load(), settledAt: null, value: null };
      const settle = () => { entry.settledAt = now(); };
      entry.promise.then((value) => { entry.value = value; }, () => {});
      entry.promise.then(settle, settle);
      slot = entry;
      return entry.promise;
    },
    // 取走预取的请求(可能还在途),取一次就没了;放太久的不用,免得漏掉期间的新消息。
    take(ref) {
      const entry = slot;
      if (!entry || entry.key !== sessionHistoryKey(ref)) return null;
      slot = null;
      return fresh(entry) ? entry.promise : null;
    },
    // 已经取到的结果,没取到就是 null;不取走。
    peek(ref) {
      return slot && slot.key === sessionHistoryKey(ref) && fresh(slot) ? slot.value : null;
    },
  };
}

export const sessionHistoryPrefetch = createSessionPrefetch();
// 模型状态和记录同时取,但切换只等记录:没赶上时先显示导航目标自带的模型名(sessionModel.js)。
export const sessionModelPrefetch = createSessionPrefetch();

// 等预取结束,但不超过上限;取失败也放行,由会话页自己显示错误。
export function waitForSessionHistory(promise, holdMs = SESSION_SWITCH_HOLD_MS) {
  return new Promise((resolve) => {
    const timer = setTimeout(resolve, holdMs);
    const done = () => { clearTimeout(timer); resolve(); };
    promise.then(done, done);
  });
}

// 侧栏一次点击会先后给出两次目标(先是「还没恢复」,再是「已恢复」)。等待期间到的同一会话
// 目标按顺序攒着,到时依次提交:实时订阅靠这个先后关系决定要不要从头补事件,不能只留最后一次。
export function createSessionSwitcher({ prefetch, commit, wait = waitForSessionHistory }) {
  let pending = null;
  return {
    open(next, options, displayed) {
      const key = sessionHistoryKey(next);
      if (pending && pending.key === key) {
        pending.steps.push([next, options]);
        return;
      }
      pending = null;
      if (!key || key === sessionHistoryKey(displayed)) {
        commit(next, options);
        return;
      }
      const task = { key, steps: [[next, options]] };
      pending = task;
      void wait(prefetch(next)).then(() => {
        if (pending !== task) return;
        pending = null;
        task.steps.forEach(([ref, stepOptions]) => commit(ref, stepOptions));
      });
    },
    cancel() { pending = null; },
    isPending: () => pending !== null,
  };
}
