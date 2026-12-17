import { normalizeHomeIconShape, normalizeHomeIconSize } from '../lib/homeAppearance.js';

// 设置 > 外观 > 首页「图标」选了自己的图时,首页标题上方显示它,取代动态 Logo。
// 尺寸改的是 .ace-home-content > .ace-home-logo 的 --ace-home-logo-size(默认 48px);
// 形状只裁 <img>(fit 不裁,其余铺满方框再裁),外层不加 overflow:hidden,
// 免得把主题挂在外层 ::before / ::after 上的装饰一起裁掉。
export default function CustomHomeIcon({ url, size, shape }) {
  const iconSize = normalizeHomeIconSize(size);
  return (
    <div
      className="ace-home-logo"
      data-home-icon="custom"
      data-home-icon-shape={normalizeHomeIconShape(shape)}
      style={{ '--ace-home-logo-size': `${iconSize}px` }}
    >
      <img className="ace-home-logo-image" src={url} alt="" draggable={false} />
    </div>
  );
}
