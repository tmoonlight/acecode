// 属性栏:精确的位置大小、旋转、对齐、填充、边框、层级。没选中东西时是这一页的版式、背景和整份的主题。
import { shapeRect } from '../../lib/slides/geometry.js';
import { canRotate, flip, layoutsOf, rotate, setBackground, setLayout, setTheme } from '../../lib/slides/actions.js';
import { SLIDE_THEMES } from '../../lib/slides/themes.js';
import { SlideButton, SlideColors, SlideNumber } from './SlideControls.jsx';

const ALIGN_ACTIONS = Object.freeze([
  ['left', 'ObjectAlignLeft', '左对齐'], ['center', 'ObjectAlignCenter', '水平居中'], ['right', 'ObjectAlignRight', '右对齐'],
  ['top', 'ObjectAlignTop', '顶端对齐'], ['middle', 'ObjectAlignMiddle', '垂直居中'], ['bottom', 'ObjectAlignBottom', '底端对齐'],
]);
const EMU_PER_POINT = 12700;
const tidy = (value) => Math.round(value * 10) / 10;

function PageDesign({ store }) {
  const layouts = layoutsOf(store);
  return (
    <aside className="ace-slide-inspector" aria-label="属性">
      <section>
        <h3>版式</h3>
        <select className="ace-slide-select" aria-label="版式" value={store.slide.layoutPartPath ?? ''}
          onChange={(event) => { void setLayout(store, layouts.find((item) => item.id === event.target.value).name); }}>
          {layouts.map((item) => <option key={item.id} value={item.id}>{item.name || item.id}</option>)}
        </select>
      </section>
      <section>
        <h3>背景</h3>
        <SlideColors allowNone value={store.frame().background?.color} onPick={(color) => { void setBackground(store, color); }} />
      </section>
      <section>
        <h3>主题</h3>
        <div className="ace-slide-themes">
          {SLIDE_THEMES.map((theme) => (
            <button key={theme.id} type="button" onClick={() => { void setTheme(store, theme.id); }}>
              <span aria-hidden="true" style={{ background: theme.back, color: theme.text }}>
                文{theme.accents.map((color) => <i key={color} style={{ background: color }} />)}
              </span>
              {theme.name}
            </button>
          ))}
        </div>
      </section>
    </aside>
  );
}

export function SlideInspector({ store }) {
  const shapes = store.selectedShapes;
  if (!shapes.length) return <PageDesign store={store} />;
  const one = shapes.length === 1 ? shapes[0] : null;
  const rect = one && shapeRect(one);
  const setRect = (patch) => store.setRects([[one.id, { ...rect, ...patch }]]);
  const plain = shapes.every((shape) => shape.kind === 'shape');
  return (
    <aside className="ace-slide-inspector" aria-label="属性">
      {one && (
        <section>
          <h3>位置和大小</h3>
          <div className="ace-slide-grid">
            <SlideNumber label="横向位置" value={tidy(rect.x)} onChange={(x) => setRect({ x })}>X</SlideNumber>
            <SlideNumber label="纵向位置" value={tidy(rect.y)} onChange={(y) => setRect({ y })}>Y</SlideNumber>
            <SlideNumber label="宽度" value={tidy(rect.w)} min={1} onChange={(w) => setRect({ w })}>宽</SlideNumber>
            <SlideNumber label="高度" value={tidy(rect.h)} min={1} onChange={(h) => setRect({ h })}>高</SlideNumber>
            {canRotate(one) && (
              <>
                <SlideNumber label="旋转角度" value={tidy(rect.rot)} min={-360} max={360} onChange={(angle) => { void rotate(store, angle); }}>旋转</SlideNumber>
                <div className="ace-slide-row">
                  <SlideButton icon="FlipHorizontal" label="水平翻转" onClick={() => { void flip(store, 'x'); }} />
                  <SlideButton icon="FlipVertical" label="垂直翻转" onClick={() => { void flip(store, 'y'); }} />
                </div>
              </>
            )}
          </div>
        </section>
      )}
      <section>
        <h3>{one ? '对齐页面' : '互相对齐'}</h3>
        <div className="ace-slide-row">
          {ALIGN_ACTIONS.map(([kind, icon, label]) => (
            <SlideButton key={kind} icon={icon} label={label} onClick={() => store.alignSelection(kind)} />
          ))}
        </div>
        {shapes.length > 2 && (
          <div className="ace-slide-row">
            <SlideButton icon="DistributeHorizontal" label="水平等间距" onClick={() => store.alignSelection('distributeX')} />
            <SlideButton icon="DistributeVertical" label="垂直等间距" onClick={() => store.alignSelection('distributeY')} />
          </div>
        )}
      </section>
      {plain && (
        <>
          <section>
            <h3>填充</h3>
            <SlideColors allowNone value={one?.resolvedFillColor} onPick={(color) => store.setFill(color)} />
          </section>
          <section>
            <h3>边框</h3>
            <SlideColors value={one?.resolvedOutlineColor} onPick={(color) => store.setStroke({ color })} />
            {one && (
              <SlideNumber label="边框粗细" min={0} max={100} value={tidy((one.outline?.width ?? EMU_PER_POINT) / EMU_PER_POINT)}
                onChange={(widthPt) => store.setStroke({ widthPt })}>粗细</SlideNumber>
            )}
          </section>
        </>
      )}
      <section>
        <h3>层级</h3>
        <div className="ace-slide-row">
          <SlideButton icon="BringToFront" label="移到最前" onClick={() => store.reorderSelection('front')} />
          <SlideButton icon="SendToBack" label="移到最后" onClick={() => store.reorderSelection('back')} />
        </div>
      </section>
    </aside>
  );
}
