// 观众窗口的页面:只有一块画面,跟着演讲者窗口走。第一次单击进入全屏(浏览器要求由用户点)。
import { useEffect, useRef, useState } from 'react';
import { api } from '../../lib/api.js';
import { setToken } from '../../lib/auth.js';
import { openSlideDeck } from '../../lib/slides/engine.js';
import { followShow } from '../../lib/slides/showChannel.js';
import { SlideShowPlayer } from '../../lib/slides/showPlayer.js';
import { showSource } from '../../lib/slides/showSource.js';
import { ShowCanvas } from './ShowCanvas.jsx';
import { useShowInput } from './SlideShow.jsx';
import '../../styles/slide-show.css';

export default function SlideShowWindow({ showId }) {
  const rootRef = useRef(null);
  const linkRef = useRef(null);
  const [show, setShow] = useState(null); // { source, player }
  const [failed, setFailed] = useState(false);
  const [full, setFull] = useState(false);
  const idle = useShowInput(rootRef, (message) => {
    if (message.action !== 'exit') linkRef.current?.input(message);
  });

  useEffect(() => {
    let player = null;
    let latest = null;
    const load = async ({ token, cwd, path, state }) => {
      latest ??= state;
      setToken(token);
      const file = await api.readSlides(cwd, path);
      const deck = await openSlideDeck(api, file.bytes, file.eastAsianFont);
      const { slides } = deck.handle.snapshot();
      const source = await showSource(api, cwd, path, { deck, slides, saved: slides });
      player = new SlideShowPlayer(source.playback, { start: 0 });
      player.follow(latest);
      document.title = path.split(/[\\/]/).at(-1);
      setShow({ source, player });
    };
    const link = followShow(showId, {
      onWelcome: (message) => { load(message).catch(() => setFailed(true)); },
      onState: (state) => { latest = state; player?.follow(state); },
    });
    linkRef.current = link;
    const onFullscreen = () => setFull(!!document.fullscreenElement);
    document.addEventListener('fullscreenchange', onFullscreen);
    return () => {
      link.stop();
      document.removeEventListener('fullscreenchange', onFullscreen);
    };
  }, [showId]);

  return (
    <div ref={rootRef} className="ace-show" data-idle={idle ? 'true' : undefined} onContextMenu={(event) => event.preventDefault()}
      onClick={() => {
        if (full) linkRef.current?.input({ action: 'next' });
        else void rootRef.current.requestFullscreen?.().catch(() => {});
      }}>
      {show && <ShowCanvas live source={show.source} player={show.player} read={(player) => player.view()} label="放映" />}
      {failed && <p className="ace-show-end">打不开这个文件</p>}
      {show && !full && !idle && <p className="ace-show-hint">单击进入全屏</p>}
    </div>
  );
}
