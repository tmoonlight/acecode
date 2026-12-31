// 底图与遮罩。遮罩红色通道 = 天空(楼群挡住烟花),绿色通道 = 水面(波纹与倒影)。
// 两张图同尺寸,换底图时必须一起重做,并更新下面两个位置(都是占图片宽高的比例)。
export const backgroundUrl = new URL('../../assets/themes/new-year-2027/background.webp', import.meta.url).href;
export const maskUrl = new URL('../../assets/themes/new-year-2027/mask.webp', import.meta.url).href;
export const HORIZON = 0.8156;
export const DAWN_X = 0.26;

function loadImage(url) {
  const image = new Image();
  image.src = url;
  return image.decode().then(() => image);
}

export async function loadSceneArt() {
  const [photo, mask] = await Promise.all([loadImage(backgroundUrl), loadImage(maskUrl)]);
  return { photo, mask, horizon: HORIZON, dawnX: DAWN_X };
}
