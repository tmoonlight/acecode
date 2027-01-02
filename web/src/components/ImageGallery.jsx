// 点开图片后左右看同一组里的其它图。
//
// 主会话和共享会话的对话外面包一层 SessionImageGallery:点开任何一行的图,前后翻的都是
// 整个会话的图,大图层也只挂在这一层 —— 挂在行里的话,那一行被尾部窗口裁掉时大图会跟着
// 消失。没有包的地方(侧边聊天、输入框)只在自己那几张里翻。

import { createContext, useCallback, useContext, useEffect, useMemo, useState } from 'react';
import { findSessionImage, locateImage, sessionImagesFromItems, stepImage } from '../lib/sessionImages.js';
import { useStableCallback } from '../lib/useStableCallback.js';
import { ImageLightbox } from './ImageLightbox.jsx';

const NO_IMAGES = Object.freeze([]);
const OpenSessionImageContext = createContext(null);

// 图片所在的那一行(图像分组时是组里第一个工具的行 id),由 TranscriptItems 提供。
export const ImageRowContext = createContext('');

// 一组图的大图层。current 是正在看的那张;onChange 收到的是「旧的一张 → 新的一张」。
export function GalleryLightbox({ images: source = NO_IMAGES, current, onChange, onClose, earlier = '', onEarlier }) {
  const images = useMemo(
    () => source.map((image, index) => (image.key ? image : { ...image, key: `image:${index}` })),
    [source],
  );
  const index = locateImage(images, current);
  const onStep = useStableCallback((delta) => {
    if (delta < 0 && index === 0) {
      if (earlier === 'available') onEarlier?.();
      return;
    }
    onChange((shown) => stepImage(images, shown, delta));
  });
  const gallery = index >= 0 && (images.length > 1 || earlier) ? {
    previous: images[index - 1] || null,
    next: images[index + 1] || null,
    earlier: index === 0 ? earlier : '',
    position: `${index + 1} / ${images.length}`,
    onStep,
  } : null;
  return <ImageLightbox preview={index >= 0 ? images[index] : current} onClose={onClose} gallery={gallery} />;
}

// 返回 [show, viewer]:show(images, index) 打开,viewer 要放进渲染结果里。
export function useImageViewer() {
  const openSessionImage = useContext(OpenSessionImageContext);
  const row = useContext(ImageRowContext);
  const [local, setLocal] = useState(null);
  const show = useCallback((images, index) => {
    const image = images[index];
    if (!image?.src) return;
    const occurrence = images.slice(0, index).filter((other) => other.src === image.src).length;
    if (openSessionImage?.({ row, src: image.src, occurrence })) return;
    setLocal({ images, current: { ...image, key: `image:${index}`, index } });
  }, [openSessionImage, row]);
  const change = useCallback((next) => {
    setLocal((state) => state && { ...state, current: next(state.current) });
  }, []);
  const viewer = local ? (
    <GalleryLightbox
      images={local.images}
      current={local.current}
      onChange={change}
      onClose={() => setLocal(null)}
    />
  ) : null;
  return [show, viewer];
}

// items 是没有折叠、没有裁掉窗口的整份记录。loadEarlier 取一页更早的记录,加载完成后兑现。
export function SessionImageGallery({ sessionId, items, hasEarlier = false, loadEarlier, children }) {
  const [opened, setOpened] = useState(null);
  // 正在往更早的记录里找上一张:0 没在找,其余是第几页。
  const [seeking, setSeeking] = useState({ page: 0, loaded: 0 });
  const current = opened?.sessionId === sessionId ? opened.image : null;
  const viewing = !!current;
  const images = useMemo(() => (viewing ? sessionImagesFromItems(items) : NO_IMAGES), [viewing, items]);

  const open = useStableCallback((target) => {
    const all = sessionImagesFromItems(items);
    const index = findSessionImage(all, target);
    if (index < 0) return false;
    stopSeeking();
    setOpened({ sessionId, image: { ...all[index], index } });
    return true;
  });
  const change = (next) => setOpened((state) => state && { ...state, image: next(state.image) });
  const stopSeeking = () => setSeeking({ page: 0, loaded: 0 });

  // 一页里可能一张图都没有,就接着取下一页,直到找到、到头、取不动或者关掉。
  const seek = useStableCallback((page, previouslyLoaded) => {
    const loaded = items.length;
    const found = locateImage(images, current) > 0;
    if (found) change((shown) => stepImage(images, shown, -1));
    if (!current || found || !hasEarlier || (page > 1 && loaded <= previouslyLoaded)) {
      stopSeeking();
      return;
    }
    Promise.resolve(loadEarlier?.()).catch(() => {}).then(() => {
      setSeeking((state) => (state.page === page ? { page: page + 1, loaded } : state));
    });
  });
  useEffect(() => {
    if (seeking.page) seek(seeking.page, seeking.loaded);
  }, [seek, seeking]);

  let earlier = '';
  if (seeking.page) earlier = 'loading';
  else if (hasEarlier) earlier = 'available';

  return (
    <OpenSessionImageContext.Provider value={open}>
      {children}
      {current ? (
        <GalleryLightbox
          images={images}
          current={current}
          // 还在往前找时用户自己翻开了,就不再替他往前翻。
          onChange={(next) => { change(next); stopSeeking(); }}
          onClose={() => { setOpened(null); stopSeeking(); }}
          earlier={earlier}
          onEarlier={() => setSeeking({ page: 1, loaded: 0 })}
        />
      ) : null}
    </OpenSessionImageContext.Provider>
  );
}
