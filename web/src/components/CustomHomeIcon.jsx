// 设置 > 外观 > 首页「图标」选了自己的图时,首页标题上方显示它,取代动态 Logo。
// 尺寸沿用 .ace-home-content > .ace-home-logo(48px),图片按比例放进去不裁切。
export default function CustomHomeIcon({ url }) {
  return (
    <div className="ace-home-logo" data-home-icon="custom">
      <img className="ace-home-logo-image" src={url} alt="" draggable={false} />
    </div>
  );
}
