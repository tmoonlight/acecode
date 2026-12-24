// Word 预览里每一页的页眉、页脚和页码。预览库只给分页符断开的页画页眉页脚,页码是文件里存着的旧数字;
// 自然排满断开的页(wordFlow.js)要自己补上,页码按实际的页数填。
const PAGE_NUMBER = 'ace-word-page-number';
const PAGE_COUNT = 'ace-word-page-count';
const KINDS = ['header', 'footer'];
const REFS = ['headerRefs', 'footerRefs'];

const inside = (node) => ['hyperlink', 'inserted', 'smartTag'].includes(node.type);

function* blocksIn(blocks, type) {
  for (const block of blocks ?? []) {
    if (block.type === type) yield block;
    if (block.type !== 'run') yield* blocksIn(block.children, type);
  }
}

// 段落里的页码域:显示结果的那几个字换成一个可以填数字的位置,没有存结果的补一个。
function markFields(list, field) {
  for (let index = 0; index < list.length; index += 1) {
    const node = list[index];
    if (inside(node)) {
      field = markFields(node.children, field);
      continue;
    }
    if (node.type !== 'run') continue;
    if (!node.fieldRun) {
      if (!field?.shown) continue;
      node.children = field.filled ? [] : [{ type: 'text', text: '1' }];
      if (!field.filled) node.className = field.className;
      field.filled = true;
      continue;
    }
    for (const { type, text, charType } of node.children) {
      if (type === 'instruction' && field && !field.shown) field.code += text;
      if (type !== 'complexField') continue;
      if (charType === 'begin') field = { code: '' };
      const name = /^\s*(PAGE|NUMPAGES)\b/i.exec(field?.code ?? '')?.[1].toUpperCase();
      if (charType === 'separate' && name) Object.assign(field, { shown: true, className: name === 'PAGE' ? PAGE_NUMBER : PAGE_COUNT });
      if (charType !== 'end') continue;
      if (name && !field.filled) {
        list.splice(index + 1, 0, { ...node, fieldRun: false, className: name === 'PAGE' ? PAGE_NUMBER : PAGE_COUNT, children: [{ type: 'text', text: '1' }] });
        index += 1;
      }
      field = null;
    }
  }
  return field;
}

// 画之前:没写页眉页脚的节沿用上一节的;没打开「奇偶页不同」时偶数页的那一份不用。返回各节的设置。
export function arrangeRunning({ documentPart: { body }, settingsPart, parts }) {
  const sections = [...body.children.map(({ sectionProps }) => sectionProps).filter(Boolean), body.props];
  const evenToo = settingsPart?._xmlDocument.getElementsByTagNameNS('*', 'evenAndOddHeaders').length > 0;
  sections.forEach((section, index) => {
    for (const name of REFS) {
      const own = section[name] ?? [];
      const before = index ? sections[index - 1][name] ?? [] : [];
      section[name] = [...own, ...before.filter(({ type }) => !own.some((item) => item.type === type))].filter(({ type }) => evenToo || type !== 'even');
    }
  });
  for (const { rootElement } of parts) {
    if (rootElement?.type !== 'header' && rootElement?.type !== 'footer') continue;
    for (const paragraph of blocksIn(rootElement.children, 'paragraph')) markFields(paragraph.children, null);
  }
  return sections;
}

// 每一节平常页(奇数页、偶数页)的页眉页脚各画一份备用。
export async function renderRunning(parsed, sections, render) {
  if (!sections.some((section) => REFS.some((name) => section[name].length))) return [];
  const breaking = () => ({ type: 'paragraph', children: [{ type: 'run', children: [{ type: 'break', break: 'page' }] }] });
  const body = {
    ...parsed.documentPart.body,
    children: sections.flatMap((section) => [breaking(), { ...breaking(), sectionProps: { ...section, titlePage: false } }]),
  };
  const host = document.createElement('div');
  await render(Object.assign(Object.create(parsed), { documentPart: Object.assign(Object.create(parsed.documentPart), { body }) }), host);
  const pages = [...host.querySelectorAll('section')];
  const pick = (page) => Object.fromEntries(KINDS.map((kind) => [kind, page?.querySelector(`:scope > ${kind}`) ?? null]));
  return sections.map((_, index) => ({ odd: pick(pages[index * 2]), even: pick(pages[index * 2 + 1]) }));
}

const ROMAN = [[1000, 'm'], [900, 'cm'], [500, 'd'], [400, 'cd'], [100, 'c'], [90, 'xc'], [50, 'l'], [40, 'xl'], [10, 'x'], [9, 'ix'], [5, 'v'], [4, 'iv'], [1, 'i']];
export function pageNumberText(number, format) {
  if (/roman$/i.test(format ?? '')) {
    let left = number;
    const text = ROMAN.map(([value, sign]) => {
      const times = Math.floor(left / value);
      left -= times * value;
      return sign.repeat(times);
    }).join('');
    return format.startsWith('upper') ? text.toUpperCase() : text;
  }
  return format === 'numberInDash' ? `- ${number} -` : String(number);
}

const originals = new WeakMap(); // 每一页 → 预览库画的那份页眉页脚

// 重新断页之前换回库画的那一份:断页是按它的高度算的,换成别的页的页眉页脚以后高度可能不同。
export function restoreRunning(page) {
  const drawn = originals.get(page);
  for (const kind of KINDS) if (drawn?.[kind]) page.querySelector(`:scope > ${kind}`)?.replaceWith(drawn[kind].cloneNode(true));
}

// 排好以后:pages 是 [{ page, sheets }],sheets 是这一页断成的几张纸(没断开就是一张)。
// 库画的页眉在这一页的最前面,页脚在内容后面:断成几张时前者属于第一张,后者属于最后一张,其余的另外放上去。
export function placeRunning(pages, { sections, running, pageSections, rest }, { markAdded, size }) {
  const total = pages.reduce((sum, { sheets }) => sum + sheets.length, 0);
  let number = 0;
  pages.forEach(({ page, sheets, covered }, index) => {
    const at = pageSections[index];
    const section = sections[at];
    const opening = pageSections[index - 1] !== at;
    if (opening && section?.pageNumber?.start > 0) number = Number(section.pageNumber.start) - 1;
    const slots = Object.fromEntries(KINDS.map((kind) => [kind, page.querySelector(`:scope > ${kind}`)]));
    if (!originals.has(page)) originals.set(page, Object.fromEntries(KINDS.map((kind) => [kind, slots[kind]?.cloneNode(true)])));
    const { paddingLeft: left, paddingRight: right, paddingTop, paddingBottom } = page.style;
    sheets.forEach((sheet, step) => {
      number += 1;
      const own = step === 0 && opening && section?.titlePage;
      const set = running[at]?.[number % 2 ? 'odd' : 'even'];
      for (const kind of KINDS) {
        const slot = step === (kind === 'header' ? 0 : sheets.length - 1) ? slots[kind] : null;
        const wanted = own || !set ? originals.get(page)[kind] : set[kind];
        if (!wanted) {
          if (slot) slot.style.visibility = 'hidden'; // 位置还占着,免得最后一页的内容多出一块地方
          continue;
        }
        const copy = wanted.cloneNode(true);
        if (slot) slot.replaceWith(copy);
        else {
          markAdded(copy);
          Object.assign(copy.style, { position: 'absolute', left, right, zIndex: covered ? '3' : '' }, kind === 'header'
            ? { top: `calc(${size(sheet.top)} + ${paddingTop})` } : { bottom: `calc(100% - ${size(sheet.top + sheet.height)} + ${paddingBottom})` });
          page.append(copy);
        }
        for (const element of copy.querySelectorAll(`.${PAGE_NUMBER}`)) element.textContent = pageNumberText(number, section?.pageNumber?.format);
        for (const element of copy.querySelectorAll(`.${PAGE_COUNT}`)) element.textContent = rest ? '' : String(total); // 还没接完时不知道一共几页
      }
    });
  });
}
