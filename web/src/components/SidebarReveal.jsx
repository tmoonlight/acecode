import { Component } from 'react';
import { SIDEBAR_REVEAL_EASING, SIDEBAR_REVEAL_ID, SIDEBAR_REVEAL_MS } from '../lib/sidebarReveal.js';

// 侧栏里会展开 / 收起的一段内容。
//   open        展开与否。收起时保留最后一次展开的内容,放完过渡再卸载。
//   contentKey  内容换了一批的标志(「加载中」变成列表、多展开几行):高度从旧值接着过渡到新值,
//               展开途中变了也从当前高度接着走,不会先停一下再跳。
//   children    内容或返回内容的函数;函数只在展开时调用,收起的分区不白算。
// 用类组件是因为要在 DOM 改动之前量旧高度(getSnapshotBeforeUpdate),函数组件没有这个时机。
// 首次挂载时已经展开的不放过渡。不理会系统的「减少动态效果」:远程桌面会话里它总是开着。
export class SidebarReveal extends Component {
  constructor(props) {
    super(props);
    this.state = { open: !!props.open, closing: false, content: null };
    this.element = null;
    this.animation = null;
    this.setElement = (element) => { this.element = element; };
  }

  static getDerivedStateFromProps({ open, children }, state) {
    if (open) {
      return { open: true, closing: false, content: typeof children === 'function' ? children() : children };
    }
    return state.open ? { open: false, closing: true } : null;
  }

  getSnapshotBeforeUpdate(previous) {
    const { open, contentKey } = this.props;
    const changed = !!previous.open !== !!open || (open && previous.contentKey !== contentKey);
    if (!changed) return null;
    return this.element ? this.element.getBoundingClientRect().height : 0;
  }

  componentDidUpdate(previous, previousState, from) {
    if (from === null || !this.element) return;
    this.animation?.cancel();
    this.animation = null;
    const { open } = this.props;
    const to = open ? this.element.getBoundingClientRect().height : 0;
    if (!this.element.animate || Math.abs(to - from) < 1) {
      this.settle();
      return;
    }
    this.element.setAttribute('data-revealing', 'true');
    const animation = this.element.animate(
      [{ height: `${from}px` }, { height: `${to}px` }],
      { id: SIDEBAR_REVEAL_ID, duration: SIDEBAR_REVEAL_MS, easing: SIDEBAR_REVEAL_EASING, fill: 'both' },
    );
    this.animation = animation;
    animation.onfinish = () => {
      if (this.animation === animation) this.settle();
    };
  }

  componentWillUnmount() {
    this.animation?.cancel();
    this.animation = null;
  }

  settle() {
    if (this.props.open) {
      this.animation?.cancel();
      this.animation = null;
      this.element?.removeAttribute('data-revealing');
    } else if (this.state.closing) {
      // 高度仍被动画按在 0,直到这次渲染把内容卸掉。
      this.setState({ closing: false, content: null });
    }
  }

  render() {
    const { open, closing, content } = this.state;
    if (!open && !closing) return null;
    return (
      <div ref={this.setElement} className="ace-sidebar-reveal" inert={closing ? '' : undefined}>
        {content}
      </div>
    );
  }
}
