#pragma once

namespace acecode::desktop {

// 画在网页上的标记:悬停和选中的外框、元素信息、拖出的区域、已保存批注的编号气泡和高亮。
// 气泡放哪里、什么轮廓与主界面的批注是同一份代码(web/src/lib/annotationBubble.js),
// 这里只负责画。所有标记都不接鼠标:网页在它们下面照常能点。
inline constexpr const char kPageAnnotationMarksRuntime[] = R"ACEMARKS(
(bubble => ui => {
  const {h, svg, layer, frame, fit, put, colour} = ui;
  const boxes = {hovered:'is-hover', selected:'is-selected', region:'is-region'};
  for (const [name, kind] of Object.entries(boxes)) boxes[name] = h('div', {class:`ace-annotation-box ${kind}`, hidden:true});
  const pins = h('div', {class:'ace-selection-annotation-layer'});
  const info = h('div', {class:'ace-annotation-info', hidden:true});
  layer.prepend(pins, ...Object.values(boxes), info);
  const drawn = new Map();
  let placed = [];
  let notes = {};
  let noted = null;
  let described = null;
  const at = (node, area) => {
    for (const [name, value] of Object.entries(area)) {
      const next = `${value}px`;
      if (node.style[name] !== next) node.style[name] = next;
    }
  };
  // 外框比元素大一圈;元素贴着网页边缘时那一侧留在网页里,否则整页大小的元素看不到框。
  const around = area => {
    const size = frame();
    const near = value => value >= 0 && value < 2 ? 0 : value - 2;
    const far = (value, limit) => value <= limit && value > limit - 2 ? limit : value + 2;
    const left = near(area.left);
    const top = near(area.top);
    return {left, top, width:far(area.left + area.width, size.width) - left, height:far(area.top + area.height, size.height) - top};
  };
  const outline = (name, bounds, extra) => {
    put(boxes[name], 'hidden', !bounds);
    if (!bounds) return;
    boxes[name].classList.toggle('is-dragging', !!extra);
    at(boxes[name], name === 'region' ? fit(bounds) : around(fit(bounds)));
  };
  const describe = target => {
    const style = getComputedStyle(target);
    const bounds = target.getBoundingClientRect();
    const swatch = h('i', {class:'ace-annotation-info-colour'});
    swatch.style.background = style.color;
    info.replaceChildren(
      h('b', {text:target.localName.slice(0, 64)}),
      h('span', {text:`${Math.round(bounds.width)} × ${Math.round(bounds.height)}`}),
      h('span', {}, swatch, colour(style.color).text),
      h('span', {text:`${style.fontSize} ${style.fontFamily.split(',')[0].replace(/["']/g, '').trim()}`}));
  };
  const paintInfo = hovered => {
    put(info, 'hidden', !hovered);
    if (!hovered) { described = null; return; }
    if (described !== hovered.target) describe(described = hovered.target);
    const area = fit(hovered.bounds);
    const size = frame();
    const below = area.top + area.height + 8;
    at(info, {left:Math.max(8, Math.min(size.width - info.offsetWidth - 8, area.left)),
      top:below + info.offsetHeight <= size.height - 8 ? below : Math.max(8, area.top - info.offsetHeight - 8)});
  };
  const create = number => {
    const path = [['path', {d:bubble.path}]];
    const shape = svg('-20 -20 40 40', {class:'ace-selection-annotation-bubble-shape'}, path);
    const note = h('span', {class:'ace-selection-annotation-bubble-tooltip ace-annotation-note', role:'tooltip'});
    const root = h('span', {class:'ace-selection-annotation-bubble', 'data-ace-annotation-pin':number}, shape,
      h('span', {class:'ace-selection-annotation-bubble-number', text:number}), note);
    const mark = {root, note, path:shape.firstChild, areas:[]};
    drawn.set(number, mark);
    pins.append(root);
    return mark;
  };
  // 说明默认在气泡右边;放不下就到左边,太靠下就往上挪。
  const paintNote = ({number, place}) => {
    const {root, note} = drawn.get(number);
    const open = noted === number && !!notes[number];
    root.classList.toggle('is-open', open);
    if (!open) return;
    put(note, 'textContent', notes[number]);
    const size = frame();
    const left = place.x + bubble.size / 2 + 9 + note.offsetWidth > size.width - 8;
    note.style.left = left ? 'auto' : '';
    note.style.right = left ? 'calc(100% + 9px)' : '';
    note.style.top = `${Math.min(-1, size.height - 8 - note.offsetHeight - place.y + bubble.size / 2)}px`;
  };
  // plain:正在调样式,底色会让人看走眼,只留细框。改过样式的批注保存后也一样。
  const paintPins = (list, plain) => {
    placed = bubble.place(list.map(pin => ({...pin, areas:pin.areas.map(area => ({...fit(area), radius:area.radius}))})), frame());
    const visible = new Set(placed.map(({number}) => number));
    for (const [number, mark] of drawn) {
      if (visible.has(number)) continue;
      for (const node of [mark.root, ...mark.areas]) node.remove();
      drawn.delete(number);
    }
    for (const pin of placed) {
      const mark = drawn.get(pin.number) || create(pin.number);
      while (mark.areas.length > pin.areas.length) mark.areas.pop().remove();
      while (mark.areas.length < pin.areas.length) {
        const area = h('i', {class:'ace-annotation-area', 'data-ace-annotation-pin-area':pin.number});
        mark.areas.push(area);
        pins.prepend(area);
      }
      mark.areas.forEach((node, index) => {
        node.classList.toggle('is-plain', plain || pin.styled);
        const {radius, ...area} = pin.areas[index];
        at(node, area);
        node.style.borderRadius = radius && radius !== '0px' ? radius : '';
      });
      at(mark.root, {left:pin.place.x - bubble.size / 2, top:pin.place.y - bubble.size / 2});
      const turned = `rotate(${pin.place.angle})`;
      if (mark.path.getAttribute('transform') !== turned) mark.path.setAttribute('transform', turned);
      paintNote(pin);
    }
  };
  return {
    paint(view, plain) {
      outline('hovered', view.hovered?.bounds);
      outline('selected', view.selected);
      outline('region', view.region, view.dragging);
      paintInfo(view.hovered);
      if (view.suspended) noted = null;
      paintPins(view.pins, plain);
    },
    setNotes(next) { notes = next || {}; placed.forEach(paintNote); },
    // 指针(视口坐标)是不是在某个气泡上;是就显示它的说明。
    point(x, y) {
      const {left, top} = fit({x, y, width:0, height:0});
      const next = placed.find(({place}) => Math.hypot(place.x - left, place.y - top) <= bubble.size / 2)?.number ?? null;
      if (next !== noted) { noted = next; placed.forEach(paintNote); }
      return noted !== null;
    },
    leave() { if (noted !== null) { noted = null; placed.forEach(paintNote); } },
    pointed:() => noted !== null,
  };
})
)ACEMARKS";

} // namespace acecode::desktop
