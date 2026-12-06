// 在首屏绘制前标记脚本可用,点阵标题由 matrix.js 接管;WebGL 不可用时它会再加 no-webgl 恢复文字标题。
document.documentElement.classList.add('js');
