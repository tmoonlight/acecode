// 单元格的数据类型:菜单里能选的几种,以及文件里已有的格式算哪一种。
export const numberFormats = () => [
  { code: 'General', label: '常规', icon: 'FormatGeneral', sample: '1234.5' },
  { code: '0.00', label: '数字', icon: 'FormatNumber', sample: '1234.50' },
  { code: '#,##0.00', label: '千分位', icon: 'FormatThousands', sample: '1,234.50' },
  { code: '¥#,##0.00', label: '货币', icon: 'FormatCurrency', sample: '¥1,234.50' },
  { code: '0.00%', label: '百分比', icon: 'FormatPercent', sample: '12.50%' },
  { code: 'yyyy/m/d', label: '日期', icon: 'Calendar', sample: '2026/3/1' },
  { code: 'h:mm:ss', label: '时间', icon: 'Clock', sample: '13:30:00' },
  { code: '@', label: '文本', icon: 'FormatText', sample: '00123' },
];

// 格式代码属于菜单里的哪一种,返回那一种的 code;都不是时返回空串。
function menuCode(code) {
  const visible = code.replace(/\[\$-[^\]]*\]/g, ''); // [$-804] 只是地区
  if (/[$¥￥€£₩₽₹]/.test(visible)) return '¥#,##0.00';
  const [bare] = visible.replace(/"[^"]*"|\\.|[_*]./g, '').replace(/\[(?![hms]+\])[^\]]*\]/gi, '').split(';');
  if (/^\s*general/i.test(bare)) return 'General';
  if (/^\s*@\s*$/.test(bare)) return '@';
  if (bare.includes('%')) return '0.00%';
  if (/[yd]|a{3,4}(?!\/)/i.test(bare)) return 'yyyy/m/d';
  if (/[hs]/i.test(bare)) return 'h:mm:ss';
  if (/m/i.test(bare)) return 'yyyy/m/d';
  if (/[#0?],[#0?]/.test(bare)) return '#,##0.00';
  return /[#0?]/.test(bare) ? '0.00' : '';
}

export function numberFormatOf(code) {
  const formats = numberFormats();
  return formats.find((format) => format.code === (code || 'General'))
    ?? formats.find((format) => format.code === menuCode(code))
    ?? { code, label: '自定义', icon: 'Sliders' };
}
