// 侧栏展开 / 收起过渡里不依赖 React 的部分,组件见 components/SidebarReveal.jsx。
// 过渡只改高度、不改透明度:半透明会让文字临时丢掉 ClearType,结束时能看到字变粗一下。
export const SIDEBAR_REVEAL_ID = 'ace-sidebar-reveal';
export const SIDEBAR_REVEAL_MS = 180;
export const SIDEBAR_REVEAL_EASING = 'cubic-bezier(.2, 0, 0, 1)';

function runningReveals(root) {
  const all = root?.getAnimations?.({ subtree: true }) || [];
  return all.filter((animation) => animation.id === SIDEBAR_REVEAL_ID && animation.playState === 'running');
}

// 展开到一半时列表还没有最终高度,这时滚动定位会停错地方。等过渡放完再定位。
export function afterSidebarReveals(root, action) {
  const running = runningReveals(root);
  if (!running.length) {
    action();
    return;
  }
  Promise.allSettled(running.map((animation) => animation.finished))
    .then(() => afterSidebarReveals(root, action));
}

// 用户点了「定位未读任务」:要马上看到那一行,不放过渡。放进微任务里,因为调用方在
// useLayoutEffect 中,同一次提交里后面的分组还没来得及开始过渡;微任务仍早于下一次绘制。
export function settleSidebarReveals(root, action) {
  queueMicrotask(() => {
    for (const animation of runningReveals(root)) {
      animation.finish();
      // 结束事件要到下一帧才来,那之前高度仍被按在这次过渡的终点(外层分区展开途中里面又多了
      // 几十行时,终点已经过时)。直接收尾,滚动才有足够的高度。
      animation.onfinish?.();
    }
    action();
  });
}
