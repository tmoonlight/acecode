// 首屏绘制前运行：标记脚本可用，并记下是否要放缓动效。
// 系统开着「减少动态效果」（远程桌面里常见）时不关效果，只放缓；?motion=full 无视这个设置。
(function () {
  var root = document.documentElement;
  root.classList.add('js');
  var full = /[?&]motion=full(&|$)/.test(location.search);
  if (!full && window.matchMedia && matchMedia('(prefers-reduced-motion: reduce)').matches) {
    root.classList.add('calm');
  }
})();
