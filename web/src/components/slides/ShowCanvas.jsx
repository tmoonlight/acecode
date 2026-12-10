// 放映的一块画面,占满所在的框、保持页面比例。live 是正在放的那块(推着进度走);预览只画静止的样子。
import { useEffect, useRef, useState } from 'react';
import { ShowPainter } from '../../lib/slides/showPainter.js';

export function ShowCanvas({ source, player, live = false, read, label }) {
  const hostRef = useRef(null);
  const canvasRef = useRef(null);
  const [size, setSize] = useState(null);
  const readRef = useRef(read);
  readRef.current = read;

  useEffect(() => {
    const observer = new ResizeObserver(([entry]) => setSize({ w: entry.contentRect.width, h: entry.contentRect.height }));
    observer.observe(hostRef.current);
    return () => observer.disconnect();
  }, []);

  useEffect(() => {
    const page = source.deck.frame(0);
    const scale = size ? Math.min(size.w / page.width, size.h / page.height) : 0;
    if (!(scale > 0)) return undefined;
    const canvas = canvasRef.current;
    canvas.style.width = `${page.width * scale}px`;
    canvas.style.height = `${page.height * scale}px`;
    const painter = new ShowPainter(source);
    painter.setScale(scale);
    let alive = true;
    let drawing = false;
    let frame = 0;
    let timer = 0;
    const draw = () => {
      if (!alive || drawing) return;
      cancelAnimationFrame(frame);
      clearTimeout(timer);
      drawing = true;
      if (live) player.tick();
      const view = readRef.current(player) ?? { ended: true };
      const pages = [view.slide, view.transition?.from.slide ?? -1].filter((index) => index >= 0);
      const shown = painter.draw(canvas, view);
      drawing = false;
      if (!shown) {
        // 这一页还没画好:表停住,好了接着走,切换和动画一点不丢。
        if (live) player.wait();
        void Promise.all(pages.map((index) => painter.prepare(index))).then(() => {
          if (!alive) return;
          if (live) player.resume();
          draw();
        });
        return;
      }
      if (!live) return;
      for (const direction of [1, -1]) if (player.neighbor(direction) >= 0) void painter.prepare(player.neighbor(direction));
      const { delay } = player;
      if (delay === 0) frame = requestAnimationFrame(draw);
      else if (delay < 2 ** 31) timer = setTimeout(draw, delay);
    };
    const stop = player.subscribe(draw);
    draw();
    return () => {
      alive = false;
      stop();
      cancelAnimationFrame(frame);
      clearTimeout(timer);
    };
  }, [live, player, size, source]);

  return (
    <div ref={hostRef} className="ace-show-canvas">
      <canvas ref={canvasRef} width={1} height={1} role="img" aria-label={label} />
    </div>
  );
}
