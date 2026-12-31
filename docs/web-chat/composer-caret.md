# 输入框的光标与焦点

代码:`web/src/lib/composerFocusReturn.js`(焦点回来时的核对)、`web/src/lib/composerDomSelection.js`
(输入前采纳页面光标)、`web/src/components/RichComposer.jsx`(接线)。

## 问题

打「你好」变成「好你」,光标一直停在第一格。最常见的触发步骤:输入框里有光标 → 点开权限菜单或模型
菜单 → 选一项或按 Esc → 接着打字。已有草稿时,字会插到草稿最前面;多行草稿的第一行还会丢掉。

原因是两件事叠在一起:

1. 菜单(`AnchoredMenu`)、对话框(`Modal`)、设置窗口在 `useLayoutEffect` 的清理里把焦点还给输入框。
   那一刻 React 正在改 DOM,自己的事件系统是关着的:浏览器的焦点已经回来,`onFocus` 却不触发。Slate
   以为自己没有焦点,之后每次插入文字都不再把光标写回页面。
2. 每次按键和输入法开始前,输入框会采纳页面上的光标(为的是字落在用户看见的地方)。页面光标停着不动,
   每个字就都插在同一处。

另外,浏览器会把重新获得焦点的 contenteditable 的光标放到最开头,所以关掉对话框后草稿的光标也会丢。

## 规则

- 输入框自己监听原生 `focusin`,在微任务里(这次 React 提交已经结束)核对:焦点在输入框、Slate 却不知道,
  就补发一次 `focusin`,Slate 和父组件的 `onFocus` 都照常处理。归还焦点的组件不用改,以后新加的弹出层
  也在覆盖范围内。
- 光标被放到最开头时还原到原来的位置。不还原的情况:鼠标点进来的(以点击的位置为准)、别的代码已经设了
  选区的、输入法正在合成的、Slate 还有没画出来的改动的。
- 按键和输入法开始前再核对一次焦点,然后才采纳页面光标。**不要**去掉这一步或调换顺序:焦点标记不对时
  直接采纳,打出来的字就是反的。
- 禁用期间的失焦 Slate 不理会,恢复后会误以为自己还有焦点、拒绝再聚焦;`focus()` 先纠正再聚焦。

## 改后验证

```powershell
node web/scripts/test-composer-focus-return.mjs
```

真浏览器,不在 `pnpm test` 里,不需要 daemon;`ACE_PLAYWRIGHT_MODULE` / `ACE_CHROMIUM_EXECUTABLE` 指定浏览器
工具,`--baseline` 用 HEAD 的输入框组件跑一遍做对照。单测是 `composerFocusReturn.test.js`、
`composerDomSelection.test.js`、`richComposerFocus.test.js`。
