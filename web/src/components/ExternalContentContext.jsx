// 「这棵子树里的内容来自对端」的开关(共享会话整页视图)。
//
// 对端发来的会话记录不可信:Markdown 图片不替对方的地址发请求,```visual 代码块只显示
// 源码、不在本机执行。会话渲染链路里凡是把记录内容当 Markdown 渲染的地方(助手正文、
// 工具卡片里的文档与完成总结、总结行)都读这个开关,所以新加渲染点时要一起接上;
// lib/sharedSessionView.test.js 按「对端内容画不出 <img> / iframe」守着。

import { createContext, useContext } from 'react';

export const ExternalContentContext = createContext(false);

export function useExternalContent(explicit = false) {
  const inherited = useContext(ExternalContentContext);
  return explicit === true || inherited === true;
}
