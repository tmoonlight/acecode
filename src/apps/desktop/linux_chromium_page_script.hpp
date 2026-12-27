#pragma once

namespace acecode::desktop {

// 只在 Linux 用 Chromium 显示界面时注入,抹平它与 WebKitGTK 的两处差别:
//
// - 拖动窗口:鼠标按下后指针归浏览器所有,来不及再叫窗口管理器接手,所以改成鼠标移到
//   标题栏时就告诉外壳哪一块能拖(TopBar.jsx 看到这个标记后提供 getDragArea)。
// - 拖进来的文件:Chromium 不给 text/uri-list,页面拿不到路径。先向外壳要路径,再把
//   同一次松手补上 uri-list 重发,页面原有的处理不用改。
inline constexpr char kLinuxChromiumPageScript[] = R"JS((function () {
  'use strict';
  window.__ACECODE_NATIVE_DRAG_AREA__ = true;
  function toFileUri(path) {
    return 'file://' + path.split('/').map(encodeURIComponent).join('/');
  }
  window.addEventListener('drop', function (event) {
    var source = event.dataTransfer;
    if (!event.isTrusted || !source || !source.files.length || source.getData('text/uri-list')) return;
    event.preventDefault();
    event.stopImmediatePropagation();
    var files = Array.from(source.files);
    var target = event.composedPath()[0];
    var init = { bubbles: true, cancelable: true, composed: true };
    ['clientX', 'clientY', 'screenX', 'screenY', 'ctrlKey', 'shiftKey', 'altKey', 'metaKey'].forEach(function (key) {
      init[key] = event[key];
    });
    window.__webview__.getFilePaths(files).then(function (paths) {
      var transfer = new DataTransfer();
      files.forEach(function (file) { transfer.items.add(file); });
      transfer.setData('text/uri-list', paths.filter(Boolean).map(toFileUri).join('\r\n'));
      init.dataTransfer = transfer;
      target.dispatchEvent(new DragEvent('drop', init));
    });
  }, true);
})();
)JS";

} // namespace acecode::desktop
