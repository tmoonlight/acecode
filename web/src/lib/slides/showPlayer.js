// 放映的进度:在第几页、动画播到第几步、什么时候开始的。只管进度,画面由 showPainter.js 按 view() 画。
// 时钟由外面给,单测里可以拨;两个窗口(演讲者和观众)靠 share() / follow() 走到同一处。
import { stepLength, stepRepeats } from './playback.js';

const DONE = Infinity;

export class SlideShowPlayer {
  // slides:每页的 { hidden, transition, steps }。
  constructor(slides, { start = 0, now = () => performance.now() } = {}) {
    this.slides = slides;
    this.clock = now;
    this.listeners = new Set();
    this.waited = 0; // 等画面准备的时间不算进动画
    this.waitingSince = null;
    this.screen = ''; // '' | 'black' | 'white'
    this.ended = false;
    this.enter(start, { slide: -1, started: 0 });
  }

  subscribe(listener) {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  emit() {
    this.listeners.forEach((listener) => listener());
  }

  now() {
    return (this.waitingSince ?? this.clock()) - this.waited;
  }

  // 下一页的画面还没画好:表先停住,好了再走。
  wait() {
    this.waitingSince ??= this.clock();
  }

  resume() {
    if (this.waitingSince === null) return;
    this.waited += this.clock() - this.waitingSince;
    this.waitingSince = null;
  }

  get steps() {
    return this.slides[this.slide].steps;
  }

  get transitionLength() {
    const { transition } = this.slides[this.slide];
    if (!this.from || !transition || transition.kind === 'none') return 0;
    return transition.kind === 'cut' && !transition.attributes.thruBlk ? 0 : transition.duration;
  }

  // from 是切换前的样子;没有就不播切换。
  enter(slide, from = null, started = 0) {
    this.slide = slide;
    this.from = from;
    this.started = started;
    this.entered = this.now();
    this.at = started ? -DONE : this.entered;
    this.ended = false;
    this.tick();
  }

  // 往前或往后找下一张要放的;隐藏的跳过。
  neighbor(direction) {
    for (let i = this.slide + direction; i >= 0 && i < this.slides.length; i += direction) if (!this.slides[i].hidden) return i;
    return -1;
  }

  get stepElapsed() {
    return this.now() - this.at;
  }

  get stepRunning() {
    return this.started > 0 && this.stepElapsed < stepLength(this.steps[this.started - 1]);
  }

  get inTransition() {
    return this.now() - this.entered < this.transitionLength;
  }

  // 返回 false 表示已经放完,该退出了。
  next() {
    if (this.screen) this.setScreen('');
    else if (this.ended) return false;
    else if (this.inTransition) this.entered = this.now() - this.transitionLength;
    else if (this.started < this.steps.length) this.startStep();
    else this.leave();
    this.tick();
    this.emit();
    return true;
  }

  startStep(at = this.now()) {
    this.started += 1;
    this.at = at;
  }

  leave() {
    const to = this.neighbor(1);
    if (to < 0) this.ended = true;
    else this.enter(to, { slide: this.slide, started: this.started });
  }

  previous() {
    const automatic = this.steps[0]?.auto ? 1 : 0;
    if (this.screen) this.setScreen('');
    else if (this.ended) this.ended = false;
    else if (this.started > automatic) {
      this.started -= 1;
      this.at = -DONE;
    } else {
      const to = this.neighbor(-1);
      if (to >= 0) this.enter(to, null, this.slides[to].steps.length);
    }
    this.emit();
  }

  goTo(slide) {
    this.screen = '';
    if (slide >= 0 && slide < this.slides.length) this.enter(slide);
    this.emit();
  }

  setScreen(screen) {
    this.screen = this.screen === screen ? '' : screen;
    this.emit();
  }

  // 到点自己做的事:进来就播的动画、定时换页。画每一帧之前调用。
  tick() {
    if (this.ended || this.screen) return;
    const shown = this.entered + this.transitionLength;
    if (this.now() < shown) return;
    if (this.started === 0 && this.steps[0]?.auto) this.startStep(shown);
    const after = this.slides[this.slide].transition?.after ?? null;
    if (after === null || this.now() < shown + after || this.stepRunning) return;
    if (this.started < this.steps.length) this.startStep();
    else this.leave();
    this.emit();
  }

  // 还要不要接着画下一帧;返回毫秒数是过这么久再看,Infinity 是等用户。
  get delay() {
    if (this.ended || this.screen || this.waitingSince !== null) return Infinity;
    if (this.inTransition || this.stepRunning || this.steps.slice(0, this.started).some(stepRepeats)) return 0;
    const after = this.slides[this.slide].transition?.after ?? null;
    return after === null ? Infinity : Math.max(0, this.entered + this.transitionLength + after - this.now());
  }

  view() {
    const { slide, started, screen, ended } = this;
    const transition = !ended && this.inTransition
      ? { ...this.slides[slide].transition, progress: (this.now() - this.entered) / this.transitionLength, from: this.from } : null;
    return { slide, started, elapsed: this.stepElapsed, transition, screen, ended };
  }

  // 再按一下会看到什么,给演讲者预览;放完了是 null。
  upcoming() {
    if (this.ended) return null;
    if (this.started < this.steps.length) return { slide: this.slide, started: this.started + 1, elapsed: DONE, transition: null };
    const slide = this.neighbor(1);
    return slide < 0 ? null : { slide, started: 0, elapsed: 0, transition: null };
  }

  // 两个窗口的钟不是同一只,传的是「过了多久」。
  share() {
    const elapsed = (time) => (Number.isFinite(time) ? this.now() - time : null);
    const { slide, from, started, screen, ended } = this;
    return { slide, from, started, screen, ended, entered: elapsed(this.entered), at: elapsed(this.at) };
  }

  follow({ slide, from, started, screen, ended, entered, at }) {
    if (!this.slides[slide]) return;
    Object.assign(this, { slide, from, started: Math.min(started, this.slides[slide].steps.length), screen, ended });
    this.entered = this.now() - (entered ?? DONE);
    this.at = this.now() - (at ?? DONE);
    this.emit();
  }
}
