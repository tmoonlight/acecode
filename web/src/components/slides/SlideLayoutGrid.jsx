// 版式选择:三列的示意图,虚线框是各占位符的位置;位置还没拿到时先只有名字。
import { useEffect, useState } from 'react';
import { layoutsOf } from '../../lib/slides/actions.js';
import { boxesOf, boxStyle, loadLayoutBoxes } from '../../lib/slides/layoutPreviews.js';

export function SlideLayoutGrid({ store, current = '', onPick }) {
  const [boxes, setBoxes] = useState(null);
  const { revision } = store;
  useEffect(() => {
    let live = true;
    void loadLayoutBoxes(store).then((map) => { if (live) setBoxes(map); });
    return () => { live = false; };
  }, [store, revision]);
  const { widthEmu: width, heightEmu: height } = store.snapshot;
  return (
    <div className="ace-slide-layouts">
      {layoutsOf(store).map((layout) => (
        <button key={layout.id} type="button" aria-pressed={layout.id === current} title={layout.name || layout.id} onClick={() => onPick(layout)}>
          <span className="ace-slide-layout-page" aria-hidden="true" style={{ aspectRatio: `${width} / ${height}` }}>
            <span>{boxesOf(boxes, layout.id).map((box, index) => <i key={index} style={boxStyle(box, width, height)} />)}</span>
          </span>
          <em>{layout.name || layout.id}</em>
        </button>
      ))}
    </div>
  );
}
