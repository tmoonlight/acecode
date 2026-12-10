// 新建 PPT 和换主题时可选的外观。名字和配色与后台的 deck_themes() 一致(slidesArchitecture.test.js 守着),
// 颜色只用来画选项旁边的色块。
export const SLIDE_THEMES = Object.freeze([
  { id: 'plain', name: '简洁', back: '#FFFFFF', text: '#1F2937', accents: ['#2563EB', '#0D9488', '#F59E0B'] },
  { id: 'business', name: '商务', back: '#1E3A5F', text: '#FFFFFF', accents: ['#1F6FB2', '#C08A2B', '#4A8C7B'] },
  { id: 'dark', name: '深色', back: '#111827', text: '#F9FAFB', accents: ['#38BDF8', '#34D399', '#FBBF24'] },
  { id: 'warm', name: '暖色', back: '#7A3E1D', text: '#FFFCF7', accents: ['#D9622B', '#E0A030', '#6B8E4E'] },
  { id: 'forest', name: '森林', back: '#1F4D36', text: '#FCFDFB', accents: ['#2F855A', '#A3B18A', '#D4A24C'] },
  { id: 'mono', name: '黑白', back: '#FFFFFF', text: '#111111', accents: ['#E11D48', '#111111', '#737373'] },
]);
