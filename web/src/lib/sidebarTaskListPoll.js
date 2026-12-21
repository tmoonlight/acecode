// 侧栏「任务」分区(无工作区会话)的定时刷新:内容没变就不重传、不重算。
//
// 这个分区每 5 秒取一次任务列表(按页取,见 sidebarTaskPaging.js;「名称」排序和
// 展开了很多行时一份结果仍然可以很大),绝大多数时候和上一份一模一样,却每次都要
// 传过来、解析、再和界面上的行逐行比一遍。服务端给每份结果一个内容指纹(revision);
// 定时刷新时带上「上次用到界面上的那一份」的指纹,内容没变,服务端只回
// { unchanged: true },界面保持原样。
//
// 只有定时刷新可以带指纹,而且只在参数与上次用掉的那份相同时带:用户操作之后的
// 刷新(改名、归档、拖动、新建)一律取完整的一份 —— 那时界面上可能有先行改动,
// 必须拿服务端的完整结果来对齐,不能听一句「没变」就算了。
//
// 另外,连续「没变」满一分钟就完整取一次。界面上有些先行改动(标记已读 / 未读)
// 如果没能送到服务端,服务端的内容确实没变,但界面已经和它不一样了;原来靠下一次
// 刷新 5 秒内纠正,现在至多一分钟。

// 连续这么多次「没变」之后,下一次定时刷新取完整结果(5 秒一次,合一分钟)。
export const TASK_LIST_UNCHANGED_LIMIT = 11;

function optionsKey(options = {}) {
  return JSON.stringify([
    Number(options.limit) > 0 ? Math.floor(Number(options.limit)) : 0,
    Array.isArray(options.expanded) ? options.expanded : [],
    options.reveal ? String(options.reveal) : '',
    options.sort ? String(options.sort) : '',
  ]);
}

export function createSidebarTaskListPoll() {
  // 上一份「已经用到界面上」的结果:{ key, revision }。
  let applied = null;
  // 那之后连续收到了多少次「没变」。
  let unchanged = 0;
  return {
    // 这次请求实际要用的参数。
    requestOptions(options = {}, { polled = false } = {}) {
      if (!polled || !applied || applied.key !== optionsKey(options)) return options;
      if (unchanged >= TASK_LIST_UNCHANGED_LIMIT) return options;
      return { ...options, ifRevision: applied.revision };
    },
    // 服务端是不是答复「和你手里那份一样」;是的话记一次(每个答复只问一遍)。
    consumeUnchanged(response) {
      const same = !!response && !Array.isArray(response) && response.unchanged === true;
      if (same) unchanged += 1;
      return same;
    },
    // 一份完整结果用到界面上之后调用;没有指纹的结果(旧服务端)不记。
    noteApplied(options = {}, response) {
      const revision = response && !Array.isArray(response) ? response.revision : '';
      applied = revision ? { key: optionsKey(options), revision: String(revision) } : null;
      unchanged = 0;
    },
    // 任务列表被别的途径改过(拖动分组、归档后的整页替换、定位展开),
    // 界面上的内容不再等于上次定时刷新的那一份:下一次定时刷新取完整结果。
    invalidate() {
      applied = null;
      unchanged = 0;
    },
  };
}
