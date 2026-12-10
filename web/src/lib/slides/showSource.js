// 放映要用到的几样东西:画面(引擎)、页面内容、存成文件后的编号、每页的切换和动画。
const NOTHING = Object.freeze({ hidden: false, transition: null, steps: [] });

// 动画按页面在文件里的部件名对上;要不到(旧后台、文件还没存上)就不带动画照样放。
export async function showSource(api, cwd, path, { deck, slides, saved }) {
  const { slides: found } = await api.slidesPlayback(cwd, path).catch(() => ({ slides: [] }));
  const byPart = new Map(found.map((item) => [item.part, item]));
  return { deck, slides, saved, playback: saved.map((slide) => byPart.get(slide.sourcePartPath) ?? NOTHING) };
}

// 按键 → 放映动作。数字先记着,回车跳到那一页。
const KEYS = Object.freeze({
  ArrowRight: 'next', ArrowDown: 'next', PageDown: 'next', ' ': 'next', n: 'next',
  ArrowLeft: 'previous', ArrowUp: 'previous', PageUp: 'previous', Backspace: 'previous', p: 'previous',
  Home: 'first', End: 'last', b: 'black', '.': 'black', w: 'white', ',': 'white', Escape: 'exit',
});

export function showKey(event, digits = '') {
  if (event.ctrlKey || event.metaKey || event.altKey) return { action: '', digits: '' };
  if (/^\d$/.test(event.key)) return { action: '', digits: (digits + event.key).slice(-4) };
  if (event.key === 'Enter') return digits ? { action: 'goto', slide: Number(digits) - 1, digits: '' } : { action: 'next', digits: '' };
  return { action: KEYS[event.key.length === 1 ? event.key.toLowerCase() : event.key] ?? '', digits: '' };
}

export function applyShowAction(player, { action, slide }) {
  if (action === 'next') return player.next();
  if (action === 'previous') player.previous();
  else if (action === 'black' || action === 'white') player.setScreen(action);
  else if (action === 'first' || action === 'last') {
    const shown = player.slides.flatMap((item, index) => (item.hidden ? [] : [index]));
    if (shown.length) player.goTo(action === 'first' ? shown[0] : shown.at(-1));
  } else if (action === 'goto') player.goTo(Math.min(player.slides.length - 1, Math.max(0, slide)));
  return true;
}
