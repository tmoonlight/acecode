// 顶栏右侧那组会话操作按钮(摘要面板 / 轨迹 / 侧边聊天 / 浏览器 / iOS 模拟器 / 会话菜单)
// 的可用性判定。会话页、新建任务首页、定时任务页、专家组件页渲染的是同一组按钮,
// 位置与数量不随页面变化;没有会话可作用时按钮禁用,而不是从顶栏消失。
//
// 「显示」只取决于宿主能力(Desktop 原生浏览器、macOS 模拟器宿主)和外层是否接了
// 摘要面板开关;「可用」才看当前页面是不是一个真实会话。浏览器例外:新建任务首页
// 也能开(页面先归属预留的会话 id,发送首条消息时随新会话一起建出来)。

export function sessionTitleActionStates({
  sessionId = '',
  auxiliaryPage = false,
  auxiliaryTitle = '',
  readOnly = false,
  starting = false,
  summaryToggle = false,
  agentBrowser = false,
  iosSimulator = false,
} = {}) {
  // 定时任务页 / 专家组件页(ChatView 的 children)即使带着上一次的会话 ref,也不是会话视图。
  const session = !!sessionId && !auxiliaryPage;
  const homePage = !sessionId && !auxiliaryPage;
  // starting:新建会话 / 建 worktree 的等待遮罩正盖着工作区。顶栏在遮罩外面,
  // 标题照常显示,但这排按钮跟着不可用(否则还能归档一个正在建 worktree 的会话)。
  const usable = session && !starting;
  return {
    session,
    // 共享会话页(别人分享给我的会话)是辅助页:这排按钮照样全部禁用,但顶栏要有标题。
    // 标题单独一个标志,不能借 session:LSP 指示灯等只属于本机会话的东西挂在 session 上。
    title: session || (auxiliaryPage && !!auxiliaryTitle),
    share: { visible: true, enabled: usable && !readOnly },
    summary: { visible: !!summaryToggle, enabled: usable },
    trajectory: { visible: true, enabled: usable },
    sideChat: { visible: true, enabled: usable && !readOnly },
    browser: { visible: !!agentBrowser, enabled: (session || homePage) && !starting },
    iosSimulator: { visible: !!iosSimulator, enabled: usable },
    sessionMenu: { visible: true, enabled: usable },
  };
}
