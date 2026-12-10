// 属性栏:精确的位置大小、对齐、填充、边框、层级。
import { shapeRect } from '../../lib/slides/geometry.js';
import { SlideButton, SlideColors, SlideNumber } from './SlideControls.jsx';

const ALIGN_ACTIONS = Object.freeze([
  ['left', 'ObjectAlignLeft', '左对齐'], ['center', 'ObjectAlignCenter', '水平居中'], ['right', 'ObjectAlignRight', '右对齐'],
  ['top', 'ObjectAlignTop', '顶端对齐'], ['middle', 'ObjectAlignMiddle', '垂直居中'], ['bottom', 'ObjectAlignBottom', '底端对齐'],
]);
const EMU_PER_POINT = 12700;
const tidy = (value) => Math.round(value * 10) / 10;

export function SlideInspector({ store }) {
  const shapes = store.selectedShapes;
  if (!shapes.length) return <aside className="ace-slide-inspector" aria-label="属性"><p className="ace-slide-empty">选中页面上的内容</p></aside>;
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
