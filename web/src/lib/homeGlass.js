// 首页磨砂卡片的底图对位(样式在 styles/home-theme-scene.css)。底图是整张夜景的模糊版,每块面板只露出
// 自己后面那一片,所以要知道面板相对动画层的位置。不用 background-attachment: fixed:面板自成图层,
// 只挪位置时浏览器不重画,光斑会停在旧位置。
const PANES = [
  '.ace-home-hint-card',
  '.ace-home-project-row',
  '.ace-inputbar-hero-card',
  '.ace-inputbar-hero-card .ace-rich-composer-input',
  '.ace-inputbar-hero-card [data-speech-footer="true"]',
  '.ace-seasonal-theme-choice > button',
].join(',');

// 在首页看得见期间调用,返回停止函数。三种观察都在画出下一帧之前回调,不会晚一帧。
// onMove 在每次重新对位后调用。
export function trackHomeGlass(layer, onMove) {
  const shell = layer.parentElement;
  const sizes = new ResizeObserver(place);
  let watched = new Set();

  function place() {
    const scene = layer.getBoundingClientRect();
    const panes = [...shell.querySelectorAll(PANES)];
    const boxes = panes.map((pane) => pane.getBoundingClientRect());
    panes.forEach((pane, index) => {
      // 边框以内才是底图的起点(background-origin 默认是 padding-box)。
      pane.style.setProperty('--ace-glass-right', `${scene.right - boxes[index].left - pane.clientLeft}px`);
      pane.style.setProperty('--ace-glass-top', `${scene.top - boxes[index].top - pane.clientTop}px`);
    });
    onMove?.();
  }

  // 页面内容换过之后重新找要看尺寸的元素;面板的大小、数量变了,别的面板会跟着挪。
  function refresh() {
    const next = new Set([layer, ...shell.querySelectorAll(`.ace-home-panel, .ace-home-content, ${PANES}`)]);
    for (const element of watched) if (!next.has(element)) sizes.unobserve(element);
    for (const element of next) if (!watched.has(element)) sizes.observe(element);
    watched = next;
    place();
  }

  const content = new MutationObserver(refresh);
  content.observe(shell.querySelector('.ace-main-content') || shell, { childList: true, subtree: true });
  shell.addEventListener('scroll', place, true);
  refresh();
  return () => {
    content.disconnect();
    sizes.disconnect();
    shell.removeEventListener('scroll', place, true);
  };
}
