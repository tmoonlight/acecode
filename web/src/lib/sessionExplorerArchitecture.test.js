import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

function source(relativePath) {
  return readFileSync(new URL(relativePath, import.meta.url), 'utf8');
}

function test(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

test('所有会话右键入口都带目录:有工作区的用工作区,没有的用任务自己的工作目录', () => {
  const sidebar = source('../components/Sidebar.jsx');
  const chatView = source('../components/ChatView.jsx');
  const miniSession = source('../components/MiniSession.jsx');
  const titleActions = source('../components/SessionTitleActions.jsx');

  assert.match(sidebar, /data-desktop-session-workspace-path=\{\(noWorkspace \? s\.working_cwd \|\| s\.workingCwd : s\.cwd\) \|\| undefined\}/);
  // 顶栏「会话菜单」按钮的 data 属性由 ChatView 组好,经共用按钮组原样铺到按钮上。
  assert.match(chatView, /'data-desktop-session-workspace-path': \(sessionIsNoWorkspace \? sidePanelCwd : ref\?\.cwd\) \|\| undefined,/);
  assert.match(titleActions, /\{\.\.\.\(states\.sessionMenu\.enabled \? sessionMenuAttributes : null\)\}/);
  assert.match(miniSession, /data-desktop-session-workspace-path=\{\(noWorkspace \? session\.working_cwd \|\| session\.workingCwd : session\.cwd\) \|\| undefined\}/);
});
