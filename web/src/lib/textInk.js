// 文字看得见的部分相对文字框偏了多少(单位 em,负数 = 偏左)。
// 全角标点自带空白:「我们该做什么？」按文字框居中时,看得见的部分是偏左的,上下两行要对齐就得算进来。
export function inkShift(text, { fontSize, letterSpacing = 0, measure }) {
  const characters = [...String(text || '').trim()];
  if (!characters.length || !(fontSize > 0)) return 0;
  const first = measure(characters[0]);
  const last = measure(characters[characters.length - 1]);
  const left = -first.actualBoundingBoxLeft;
  const right = last.width - last.actualBoundingBoxRight + letterSpacing;
  const shift = (left - right) / 2 / fontSize;
  return Number.isFinite(shift) ? shift : 0;
}

// 量页面上一行文字;折成多行时每行空白不同,不偏移。
export function elementInkShift(element) {
  const style = getComputedStyle(element);
  const fontSize = parseFloat(style.fontSize);
  if (element.getBoundingClientRect().height > fontSize * 2) return 0;
  const context = document.createElement('canvas').getContext('2d');
  if (!context) return 0;
  context.font = `${style.fontStyle} ${style.fontWeight} ${style.fontSize} ${style.fontFamily}`;
  return inkShift(element.textContent, { fontSize, letterSpacing: parseFloat(style.letterSpacing) || 0, measure: (character) => context.measureText(character) });
}
