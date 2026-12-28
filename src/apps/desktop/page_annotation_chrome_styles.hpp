#pragma once

namespace acecode::desktop {

// 网页内批注界面(标记 / 工具条 / 卡片 / 下拉 / 丢弃确认)自己的样式,一条规则一行。
// 气泡、高亮、批注框和浮动条的按钮与主界面共用,在它前面(page_annotation_shared.hpp),
// 这里只写摆放和网页里才有的部分。
// 以 JS 模板字符串的形式随运行时传入,装进批注层自己的 closed shadow root
// (constructed stylesheet),与网页样式互不影响。颜色变量由 WebUI 随 start /
// set_chrome 传来,所以这里只引用 --ace-*,不写死明暗两套。
inline constexpr const char kPageAnnotationChromeStyles[] = R"ACECSS(`
:host { all: initial !important; display: block !important; position: fixed !important; inset: 0 !important; width: auto !important; height: auto !important; margin: 0 !important; padding: 0 !important; border: 0 !important; overflow: visible !important; background: none !important; pointer-events: none !important; z-index: 2147483647 !important; }
.ace-annotation-layer { position: absolute; inset: 0; z-index: 10; pointer-events: none; transform-origin: 0 0; color: var(--ace-fg); font-size: 14px; font-weight: 400; line-height: 1.5; text-align: left; user-select: none; -webkit-user-select: none; -webkit-font-smoothing: antialiased; text-rendering: optimizeLegibility; }
:where(.ace-annotation-layer *) { box-sizing: border-box; margin: 0; padding: 0; border: 0 solid; }
:where(.ace-annotation-layer :is(button, input, textarea)) { border-radius: 0; background: transparent; color: inherit; font: inherit; letter-spacing: inherit; }
:where(.ace-annotation-layer :is(input, textarea)) { user-select: text; -webkit-user-select: text; }
:where(.ace-annotation-layer svg) { display: block; flex: none; vertical-align: middle; }
.ace-annotation-layer [hidden] { display: none !important; }
.ace-annotation-layer ::-webkit-scrollbar { width: 12px; height: 12px; }
.ace-annotation-layer ::-webkit-scrollbar-track { background: transparent; }
.ace-annotation-layer ::-webkit-scrollbar-corner { background: transparent; }
.ace-annotation-layer ::-webkit-scrollbar-thumb { border: 4px solid transparent; border-radius: 999px; background-color: var(--ace-annotation-thumb); background-clip: padding-box; }
.ace-annotation-layer ::-webkit-scrollbar-thumb:hover { background-color: var(--ace-scrollbar-thumb-hover-color); }
.ace-annotation-layer ::-webkit-scrollbar-button { display: none; width: 0; height: 0; }
.ace-annotation-layer * { --ace-annotation-thumb: transparent; }
.ace-annotation-layer :is(*:hover, *:focus-within) { --ace-annotation-thumb: var(--ace-scrollbar-thumb-color); }
.ace-annotation-layer:not(.is-keyboard) :focus-visible { outline: none; }
.ace-annotation-layer button:focus-visible { outline: 2px solid var(--ace-accent); outline-offset: 1px; }
.ace-annotation-box { position: absolute; z-index: 5; border: 2px solid var(--ace-accent); border-radius: 4px; }
.ace-annotation-box.is-hover { border-width: 1px; border-style: dashed; }
.ace-annotation-box.is-region { border-radius: 6px; }
.ace-annotation-box.is-dragging { border-width: 1px; border-style: dashed; background: rgba(var(--ace-accent-rgb), 0.1); }
.ace-annotation-area.is-plain { background: none; box-shadow: inset 0 0 0 1px rgba(var(--ace-accent-rgb), 0.55); }
.ace-annotation-layer .ace-selection-annotation-bubble { pointer-events: none; }
.ace-annotation-layer .ace-annotation-note { width: max-content; max-width: min(280px, 60vw); white-space: pre-wrap; overflow-wrap: anywhere; pointer-events: none; }
.ace-annotation-info { position: absolute; z-index: 6; display: grid; grid-template-columns: auto auto; justify-content: space-between; gap: 2px 16px; max-width: 280px; padding: 7px 10px; border: 1px solid var(--ace-border); border-radius: 9px; background: var(--ace-surface); color: var(--ace-fg-2); box-shadow: var(--ace-shadow-lg); font-size: 12px; line-height: 18px; font-variant-numeric: tabular-nums; white-space: nowrap; }
.ace-annotation-info > * { min-width: 0; overflow: hidden; text-overflow: ellipsis; }
.ace-annotation-info > :nth-child(even) { text-align: right; }
.ace-annotation-info > b { color: var(--ace-fg); font-weight: 600; }
.ace-annotation-info-colour { display: inline-block; width: 10px; height: 10px; margin-right: 6px; border-radius: 5px; box-shadow: inset 0 0 0 1px rgba(128, 128, 128, 0.4); vertical-align: -1px; }
.ace-annotation-toolbar { z-index: 20; pointer-events: auto; left: 50%; bottom: 16px; gap: 2px; max-width: calc(100% - 24px); }
.ace-annotation-grip { flex: none; display: inline-flex; align-items: center; justify-content: center; width: 22px; height: 28px; border-radius: 6px; color: var(--ace-fg-mute); cursor: grab; touch-action: none; }
.ace-annotation-grip:hover { background: var(--ace-surface-hi); }
.ace-annotation-grip:active { cursor: grabbing; }
.ace-annotation-count { margin: 0 6px 0 2px; font-weight: 500; font-variant-numeric: tabular-nums; white-space: nowrap; }
.ace-annotation-toolbar-error, .ace-annotation-toolbar-note { min-width: 0; max-width: 220px; margin: 0 8px 0 4px; overflow: hidden; color: var(--ace-fg-mute); font-size: 12px; text-overflow: ellipsis; white-space: nowrap; }
.ace-annotation-toolbar-error { color: var(--ace-danger); }
.ace-annotation-layer .ace-annotation-send { margin-right: 2px; padding: 0 12px; background: var(--ace-accent); color: #fff; font-weight: 500; }
.ace-annotation-layer .ace-annotation-send:hover:not(:disabled) { background: var(--ace-accent); filter: brightness(1.08); }
.ace-annotation-tooltip { position: absolute; z-index: 90; display: inline-flex; align-items: center; gap: 8px; max-width: 260px; padding: 5px 8px; transform: translateX(-50%); border-radius: 6px; background: var(--ace-fg); color: var(--ace-surface); box-shadow: 0 4px 14px rgba(0, 0, 0, 0.18); font-size: 12px; line-height: 1.35; white-space: nowrap; pointer-events: none; }
.ace-annotation-card { position: absolute; z-index: 30; pointer-events: auto; display: flex; flex-direction: column; max-width: calc(100% - 16px); max-height: calc(100% - 16px); overflow: hidden; font-size: 13px; }
.ace-annotation-card.is-adjusting { max-height: var(--ace-annotation-adjust-height, min(460px, calc(100% - 16px))); }
.ace-annotation-card > * { flex: none; }
.ace-annotation-card > .ace-annotation-comment { resize: none; }
.ace-annotation-card .ace-selection-annotation-footer { flex-wrap: nowrap; }
.ace-annotation-layer .ace-annotation-adjust { height: 24px; padding: 0 7px 0 5px; gap: 5px; color: var(--ace-fg-2); font-size: 12px; }
.ace-annotation-layer .ace-annotation-adjust[aria-expanded="true"] { background: var(--ace-accent-bg); color: var(--ace-accent); }
.ace-annotation-card .ace-selection-annotation-actions button:disabled { opacity: 0.45; cursor: default; }
.ace-annotation-submit kbd { font: inherit; font-size: 11px; line-height: 1; opacity: 0.7; }
.ace-annotation-design-handle { display: flex; align-items: center; justify-content: space-between; gap: 8px; padding: 6px 2px 2px 8px; color: var(--ace-fg-2); }
.ace-annotation-target-tag { flex: 0 1 auto; min-width: 0; overflow: hidden; font-size: 12px; font-weight: 600; text-overflow: ellipsis; white-space: nowrap; }
.ace-annotation-design-grip { display: inline-flex; align-items: center; justify-content: center; width: 24px; height: 24px; border-radius: 6px; color: var(--ace-fg-mute); cursor: grab; touch-action: none; }
.ace-annotation-design-grip:hover { background: var(--ace-surface-hi); }
.ace-annotation-design-grip:active { cursor: grabbing; }
.ace-annotation-card > .ace-annotation-editor { flex: 0 1 auto; display: flex; flex-direction: column; gap: 8px; min-width: 0; min-height: 0; max-height: 240px; padding: 2px 0 2px 8px; overflow-x: hidden; overflow-y: auto; overscroll-behavior: contain; scrollbar-gutter: stable; }
.ace-annotation-editor fieldset:disabled { opacity: 0.6; }
.ace-annotation-design { display: flex; flex-direction: column; gap: 4px; --ace-annotation-value-width: min(176px, 60%); }
.ace-annotation-text-field { display: flex; flex-direction: column; gap: 4px; padding: 0 2px 2px 0; color: var(--ace-fg-2); }
.ace-annotation-text-input:focus { box-shadow: 0 0 0 2px var(--ace-accent); }
.ace-annotation-text-input:disabled { opacity: 0.55; }
.ace-annotation-text-error, .ace-annotation-card-error { color: var(--ace-danger); font-size: 12px; line-height: 18px; overflow-wrap: anywhere; }
.ace-annotation-card-error { padding: 6px 4px 0; }
.ace-annotation-row { display: grid; grid-template-columns: minmax(0, 1fr) var(--ace-annotation-value-width); align-items: center; min-width: 0; min-height: 28px; column-gap: 12px; }
.ace-annotation-row > span:first-child { justify-self: start; min-width: 0; color: var(--ace-fg-2); line-height: 20px; }
.ace-annotation-dimensions, .ace-annotation-pair { position: relative; display: flex; flex-direction: column; gap: 4px; }
.ace-annotation-pair-lock { position: absolute; top: 50%; right: calc(var(--ace-annotation-value-width) + 10px); z-index: 2; width: 26px; height: 62px; transform: translateY(-50%); pointer-events: none; }
.ace-annotation-pair-bracket { position: absolute; inset: 0; color: var(--ace-border); }
.ace-annotation-pair-lock-button { position: absolute; top: 50%; right: -7px; display: inline-flex; align-items: center; justify-content: center; width: 20px; height: 20px; transform: translateY(-50%); border-radius: 6px; background: var(--ace-surface); color: var(--ace-fg-mute); cursor: pointer; pointer-events: auto; }
.ace-annotation-pair-lock-button:hover { background: var(--ace-surface-hi); color: var(--ace-fg); }
.ace-annotation-pair-lock-button[aria-pressed="true"] { background: var(--ace-accent-bg); color: var(--ace-accent); }
.ace-annotation-expand { display: inline-flex; align-items: center; gap: 4px; width: fit-content; max-width: 100%; min-height: 28px; margin-left: -4px; padding: 0 4px; border-radius: 6px; color: var(--ace-fg-2); line-height: 20px; cursor: pointer; }
.ace-annotation-expand:hover { background: var(--ace-surface-hi); }
.ace-annotation-expand svg { color: var(--ace-fg-mute); transition: transform 120ms ease; }
.ace-annotation-expand svg.is-open { transform: rotate(90deg); }
.ace-annotation-spacing-values { display: grid; grid-template-columns: repeat(auto-fit, minmax(45px, 1fr)); gap: 4px; min-width: 0; }
.ace-annotation-spacing { display: flex; flex-direction: column; gap: 4px; }
.ace-annotation-spacing > .ace-annotation-row { grid-template-columns: minmax(64px, 1fr) minmax(0, 236px); }
.ace-annotation-value-pair { display: grid; grid-template-columns: repeat(2, minmax(45px, 1fr)); gap: 4px; min-width: 0; }
.ace-annotation-value-cell { display: flex; align-items: center; justify-content: flex-end; gap: 6px; min-width: 0; width: 100%; }
.ace-annotation-value-cell.is-compact { gap: 1px; }
.ace-annotation-reset { flex: none; display: none; align-items: center; justify-content: center; width: 20px; height: 20px; border-radius: 6px; color: var(--ace-fg-mute); cursor: pointer; }
.ace-annotation-value-cell.has-reset .ace-annotation-reset { display: inline-flex; }
.ace-annotation-value-cell.is-compact .ace-annotation-reset { width: 13px; }
.ace-annotation-reset:hover { background: var(--ace-surface-hi); color: var(--ace-fg); }
.ace-annotation-layer .ace-annotation-value-box { flex: 1 1 0; min-width: 0; gap: 2px; height: 26px; }
.ace-annotation-layer .ace-annotation-value-box > input { height: 100%; appearance: textfield; -moz-appearance: textfield; }
.ace-annotation-value-box > input::-webkit-outer-spin-button, .ace-annotation-value-box > input::-webkit-inner-spin-button { margin: 0; -webkit-appearance: none; }
.ace-annotation-layer .ace-annotation-value-box.is-compact { gap: 1px; padding: 0 5px; font-size: 12px; }
.ace-annotation-layer .ace-annotation-value-box.is-invalid { box-shadow: 0 0 0 2px var(--ace-danger); }
.ace-annotation-select-trigger { flex: none; display: inline-flex; align-items: center; justify-content: center; width: 20px; height: 22px; margin-right: -6px; border-radius: 5px; color: var(--ace-fg-mute); cursor: pointer; }
.ace-annotation-select-trigger:hover, .ace-annotation-select-trigger[aria-expanded="true"] { background: var(--ace-surface); color: var(--ace-fg); }
.ace-annotation-colour { flex: none; }
.ace-annotation-colour > input { position: absolute; inset: 0; width: 100%; height: 100%; opacity: 0; cursor: pointer; }
.ace-annotation-colour:focus-within { outline: 2px solid var(--ace-accent); outline-offset: 1px; }
.ace-annotation-layer .ace-annotation-select-menu { position: absolute; z-index: 80; pointer-events: auto; display: flex; flex-direction: column; max-height: 220px; padding: 4px; overflow-y: auto; }
.ace-annotation-select-option { display: flex; align-items: center; justify-content: space-between; gap: 8px; width: 100%; min-height: 28px; padding: 0 8px; border-radius: 6px; font-size: 13px; text-align: start; cursor: pointer; }
.ace-annotation-select-option > span { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ace-annotation-select-option:hover { background: var(--ace-surface-hi); }
.ace-annotation-select-option[aria-selected="true"] { color: var(--ace-accent); }
.ace-annotation-dialog-layer { position: absolute; inset: 0; z-index: 200; display: flex; align-items: center; justify-content: center; padding: 16px; background: rgba(0, 0, 0, 0.35); pointer-events: auto; }
.ace-annotation-dialog { width: 360px; max-width: 100%; max-height: 100%; overflow-y: auto; padding: 20px; border: 1px solid var(--ace-border); border-radius: 12px; background: var(--ace-surface); box-shadow: var(--ace-shadow-lg); outline: none; }
.ace-annotation-dialog h2 { color: var(--ace-fg); font-size: 15px; font-weight: 600; line-height: 1.5; }
.ace-annotation-dialog p { color: var(--ace-fg-2); font-size: var(--ace-font-size-13, 13px); line-height: 20px; }
.ace-annotation-dialog h2 + p { margin-top: 8px; }
.ace-annotation-dialog-actions { display: flex; justify-content: flex-end; gap: 8px; margin-top: 20px; }
.ace-annotation-dialog-actions button { height: 32px; padding: 0 12px; border: 1px solid var(--ace-border); border-radius: 8px; color: var(--ace-fg-2); font-size: var(--ace-font-size-13, 13px); line-height: 1.5; cursor: pointer; }
.ace-annotation-dialog-actions button:hover { background: var(--ace-surface-hi); }
.ace-annotation-dialog-actions button.is-danger { border: 0; background: var(--ace-danger); color: #fff; font-weight: 500; }
.ace-annotation-dialog-actions button.is-danger:hover { filter: brightness(1.08); }
`)ACECSS";

} // namespace acecode::desktop
