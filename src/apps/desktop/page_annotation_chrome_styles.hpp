#pragma once

namespace acecode::desktop {

// 网页内批注界面(工具条 / 卡片 / 下拉 / 气泡 / 丢弃确认)的样式,一条规则一行。
// 以 JS 模板字符串的形式随运行时传入,装进批注层自己的 closed shadow root
// (constructed stylesheet),与网页样式互不影响。颜色变量由 WebUI 随 start /
// set_chrome 传来,所以这里只引用 --ace-*,不写死明暗两套。
inline constexpr const char kPageAnnotationChromeStyles[] = R"ACECSS(`
:host { all: initial !important; display: block !important; position: fixed !important; inset: 0 !important; width: auto !important; height: auto !important; margin: 0 !important; padding: 0 !important; border: 0 !important; overflow: visible !important; background: none !important; pointer-events: none !important; z-index: 2147483647 !important; }
.ace-annotation-layer { position: absolute; inset: 0; z-index: 10; pointer-events: none; transform-origin: 0 0; color: var(--ace-fg); font-size: 14px; font-weight: 400; line-height: 1.5; text-align: left; user-select: none; -webkit-user-select: none; -webkit-font-smoothing: antialiased; text-rendering: optimizeLegibility; }
:where(.ace-annotation-layer *) { box-sizing: border-box; margin: 0; padding: 0; border: 0 solid; }
:where(.ace-annotation-layer :is(button, input, textarea)) { border-radius: 0; background: transparent; color: inherit; font: inherit; letter-spacing: inherit; }
:where(.ace-annotation-layer :is(input, textarea)) { user-select: text; -webkit-user-select: text; }
:where(.ace-annotation-layer svg) { display: block; vertical-align: middle; }
.ace-annotation-layer ::placeholder { color: color-mix(in oklab, currentcolor 50%, transparent); opacity: 1; }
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
.ace-annotation-toolbar { position: absolute; z-index: 20; pointer-events: auto; left: 50%; bottom: 16px; transform: translateX(-50%); display: flex; align-items: center; gap: 4px; max-width: calc(100% - 24px); height: 52px; padding: 8px 10px 8px 12px; border: 1px solid transparent; border-radius: 14px; background: #3a3a3a; color: #f7f7f7; box-shadow: 0 1px 2px rgba(0, 0, 0, 0.12), 0 8px 22px rgba(0, 0, 0, 0.24); isolation: isolate; }
.ace-annotation-toolbar > button { width: 34px; height: 34px; flex: 0 0 auto; display: inline-flex; align-items: center; justify-content: center; border: 0; border-radius: 10px; background: transparent; color: inherit; cursor: pointer; }
.ace-annotation-toolbar > button:hover:not(:disabled) { background: rgba(255, 255, 255, 0.08); }
.ace-annotation-toolbar > button[aria-pressed="true"] { background: rgba(255, 255, 255, 0.14); }
.ace-annotation-toolbar > button:disabled { opacity: 0.35; cursor: default; }
.ace-annotation-toolbar > button.ace-annotation-send { width: auto; min-width: 64px; height: 36px; margin-left: 4px; padding: 0 16px; border-radius: 12px; background: #3b93ff; color: #fff; font: inherit; font-size: 15px; font-weight: 650; letter-spacing: 0.02em; }
.ace-annotation-toolbar > button.ace-annotation-send:hover:not(:disabled) { background: #2b84f3; }
.ace-annotation-grip { display: grid; grid-template-columns: repeat(2, 3px); gap: 3px 3px; width: 16px; height: 22px; align-content: center; justify-content: center; margin: 0 4px 0 2px; opacity: 0.92; cursor: grab; touch-action: none; }
.ace-annotation-grip:active { cursor: grabbing; }
.ace-annotation-grip i { width: 3px; height: 3px; border-radius: 50%; background: currentColor; }
.ace-annotation-count { min-width: 104px; margin: 0 10px 0 2px; font-size: 15px; font-weight: 650; font-variant-numeric: tabular-nums; text-align: center; white-space: nowrap; letter-spacing: 0.01em; }
.ace-annotation-toolbar-error { min-width: 0; max-width: 220px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: #ffb4b4; font-size: 12px; }
.ace-annotation-toolbar-note { color: rgba(255, 255, 255, 0.72); font-size: 12px; white-space: nowrap; }
.ace-annotation-tooltip { position: absolute; z-index: 90; display: inline-flex; align-items: center; gap: 8px; max-width: 240px; padding: 6px 9px; transform: translateX(-50%); border-radius: 7px; background: #2f2f2f; color: #fff; box-shadow: 0 6px 18px rgba(0, 0, 0, 0.22); font-size: 12px; line-height: 1.25; white-space: nowrap; pointer-events: none; }
.ace-annotation-tooltip kbd { padding: 1px 5px; border: 1px solid rgba(255, 255, 255, 0.25); border-radius: 4px; color: rgba(255, 255, 255, 0.78); font: inherit; font-size: 11px; }
.ace-annotation-card { position: absolute; z-index: 30; pointer-events: auto; display: flex; flex-direction: column; --ace-annotation-value-width: 136px; width: 294px; max-width: calc(100% - 16px); max-height: calc(100% - 16px); min-height: 44px; box-sizing: border-box; overflow: hidden; padding: 0; border: 1px solid rgba(var(--ace-fg-rgb, 31, 31, 31), 0.26); border-radius: 16px; background: var(--ace-surface); color: var(--ace-fg); box-shadow: 0 1px 2px rgba(0, 0, 0, 0.04), 0 10px 24px rgba(0, 0, 0, 0.1); font-size: 14px; }
.ace-annotation-card:not(.is-adjusting) { justify-content: center; }
.ace-annotation-card.is-adjusting { --ace-annotation-value-width: 176px; width: var(--ace-annotation-adjust-width, min(380px, calc(100% - 16px))); max-height: var(--ace-annotation-adjust-height, min(460px, calc(100% - 16px))); padding: 0; }
.ace-annotation-adjust, .ace-annotation-cancel { border: 0; background: transparent; color: var(--ace-fg-2); cursor: pointer; }
.ace-annotation-adjust { position: static; flex: 0 0 auto; display: inline-flex; align-items: center; justify-content: center; width: 28px; height: 28px; padding: 0; border-radius: 8px; }
.ace-annotation-card-header { display: flex; align-items: center; gap: 6px; min-height: 44px; padding: 8px 46px 8px 6px; box-sizing: border-box; }
.ace-annotation-card.is-adjusting .ace-annotation-card-header { padding: 8px 16px 8px 6px; }
.ace-annotation-adjust[aria-expanded="true"], .ace-annotation-adjust:hover, .ace-annotation-adjust:focus-visible { background: rgba(var(--ace-fg-rgb), 0.1); color: var(--ace-fg); }
.ace-annotation-adjust:active { background: rgba(var(--ace-fg-rgb), 0.16); }
.ace-annotation-adjust:focus-visible { outline: 2px solid var(--ace-accent); outline-offset: 1px; }
.ace-annotation-cancel { height: 28px; padding: 0 12px; border: 1px solid rgba(var(--ace-fg-rgb), 0.24); border-radius: 8px; background: transparent; color: var(--ace-fg-2); font: inherit; font-size: 13px; line-height: 1.2; transition: background-color 120ms ease, border-color 120ms ease, color 120ms ease; }
.ace-annotation-cancel:hover:not(:disabled) { border-color: rgba(var(--ace-fg-rgb), 0.34); background: rgba(var(--ace-fg-rgb), 0.1); color: var(--ace-fg); }
.ace-annotation-cancel:active:not(:disabled) { background: rgba(var(--ace-fg-rgb), 0.13); }
.ace-annotation-cancel:focus-visible { outline: 2px solid var(--ace-accent, #3b82f6); outline-offset: 1px; }
.ace-annotation-actions { position: absolute; right: 8px; bottom: 8px; display: flex; align-items: center; justify-content: flex-end; gap: 8px; }
.ace-annotation-card:not(.is-adjusting) .ace-annotation-actions { top: 50%; bottom: auto; transform: translateY(-50%); }
.ace-annotation-card.is-adjusting .ace-annotation-actions { position: static; left: auto; right: auto; bottom: auto; flex: 0 0 auto; padding: 10px 12px; border-top: 1px solid var(--ace-border-soft); background: var(--ace-surface); justify-content: space-between; }
.ace-annotation-editor { display: flex; flex-direction: column; gap: 8px; min-width: 0; padding: 8px 0 0; }
.ace-annotation-card.is-adjusting .ace-annotation-editor { flex: 0 1 auto; min-height: 0; max-height: 230px; overflow-y: auto; overflow-x: hidden; overscroll-behavior: contain; padding: 8px 0 2px; scrollbar-gutter: stable; }
.ace-annotation-editor fieldset { display: flex; flex-direction: column; gap: 8px; margin: 0; border: 0; padding: 0; }
.ace-annotation-editor fieldset:disabled { opacity: 0.6; }
.ace-annotation-comment { flex: 1 1 auto; min-width: 0; width: auto; min-height: 28px; height: 28px; resize: none; overflow: hidden; border: 0; outline: none; background: transparent; color: var(--ace-fg); font: inherit; line-height: 28px; }
.ace-annotation-card.is-adjusting .ace-annotation-comment { height: auto; min-height: 28px; max-height: 84px; overflow: auto; padding: 4px 0; line-height: 20px; }
.ace-annotation-submit { flex: 0 0 auto; width: 28px; height: 28px; display: inline-flex; align-items: center; justify-content: center; border: 0; border-radius: 999px; background: var(--ace-fg); color: var(--ace-surface); cursor: pointer; }
.ace-annotation-design-handle { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex: 0 0 auto; min-height: 28px; margin: 0; padding: 0 16px; background: transparent; color: var(--ace-fg-2); user-select: none; }
.ace-annotation-design-grip { display: inline-flex; align-items: center; justify-content: center; width: 28px; height: 28px; padding: 0; border: 0; border-radius: 7px; background: transparent; color: var(--ace-fg-2); opacity: 0.72; cursor: grab; touch-action: none; }
.ace-annotation-design-grip:hover { background: rgba(var(--ace-fg-rgb), 0.08); color: var(--ace-fg); opacity: 1; }
.ace-annotation-design-grip:active { cursor: grabbing; }
.ace-annotation-design { display: flex; flex-direction: column; gap: 6px; padding: 8px 16px 0; }
.ace-annotation-target-tag { flex: 0 1 auto; min-width: 0; overflow: hidden; color: var(--ace-fg-2); font-size: 14px; line-height: 20px; text-overflow: ellipsis; white-space: nowrap; }
.ace-annotation-text-field { display: flex; flex-direction: column; gap: 6px; padding: 0 16px; color: var(--ace-fg); font-size: 14px; line-height: 20px; }
.ace-annotation-text-field > span { color: var(--ace-fg-2); font-size: 14px; line-height: 20px; margin: 0; padding: 0; }
.ace-annotation-text-input { width: 100%; box-sizing: border-box; min-height: 58px; resize: vertical; border: 1px solid transparent; border-radius: 8px; background: rgba(var(--ace-fg-rgb), 0.05); padding: 6px 8px; color: var(--ace-fg); font: inherit; font-size: 14px; line-height: 20px; outline: none; }
.ace-annotation-text-input:focus { border-color: var(--ace-accent, #3b82f6); }
.ace-annotation-text-input:disabled { opacity: 0.55; }
.ace-annotation-text-error { color: var(--ace-danger, #dc2626); font-size: 12px; }
.ace-annotation-row { display: flex; align-items: center; min-width: 0; gap: 8px; }
.ace-annotation-row { display: grid; grid-template-columns: minmax(96px, 1fr) var(--ace-annotation-value-width); align-items: center; min-height: 28px; column-gap: 12px; }
.ace-annotation-row > span:first-child { color: var(--ace-fg-2); font-size: 14px; line-height: 20px; }
.ace-annotation-row > span:first-child { display: block; box-sizing: border-box; justify-self: start; min-width: 0; margin: 0; padding: 0; border: 0; text-align: start; }
.ace-annotation-dimensions { position: relative; display: flex; flex-direction: column; gap: 6px; }
.ace-annotation-pair { position: relative; display: flex; flex-direction: column; gap: 6px; }
.ace-annotation-pair-lock { position: absolute; top: 50%; right: calc(var(--ace-annotation-value-width) + 10px); z-index: 2; width: 26px; height: 62px; transform: translateY(-50%); pointer-events: none; }
.ace-annotation-pair-bracket { position: absolute; inset: 0; color: rgba(var(--ace-fg-rgb), 0.28); }
.ace-annotation-pair-lock-button { position: absolute; top: 50%; right: -5px; display: inline-flex; align-items: center; justify-content: center; box-sizing: border-box; width: 16px; height: 16px; padding: 0; transform: translateY(-50%); border: 1px solid transparent; border-radius: 999px; background: var(--ace-surface); box-shadow: 0 1px 4px rgba(0, 0, 0, 0.2); color: var(--ace-fg-2); cursor: pointer; pointer-events: auto; transition: background-color 120ms ease, color 120ms ease; }
.ace-annotation-pair-lock-button svg { width: 12px; height: 12px; }
.ace-annotation-pair-lock-button:hover { background: rgba(var(--ace-fg-rgb), 0.1); color: var(--ace-fg); }
.ace-annotation-pair-lock-button[aria-pressed="true"] { color: var(--ace-fg); background: rgba(var(--ace-fg-rgb), 0.08); }
.ace-annotation-pair-lock-button:focus-visible { outline: 2px solid var(--ace-accent, #3b82f6); outline-offset: 2px; }
.ace-annotation-expand { display: inline-flex; align-items: center; justify-content: flex-start; gap: 4px; width: fit-content; max-width: 100%; min-height: 28px; margin: 0; padding: 0 2px; padding-inline: 2px; border: 0; border-radius: 6px; background: transparent; color: var(--ace-fg-2); font: inherit; font-size: 14px; line-height: 20px; text-align: start; cursor: pointer; }
.ace-annotation-expand:hover { background: rgba(var(--ace-fg-rgb), 0.06); }
.ace-annotation-expand svg { color: rgba(var(--ace-fg-rgb), 0.45); transition: transform 120ms ease; }
.ace-annotation-expand svg.is-open { transform: rotate(90deg); }
.ace-annotation-spacing-values { display: grid; grid-template-columns: repeat(auto-fit, minmax(45px, 1fr)); gap: 4px; min-width: 0; }
.ace-annotation-spacing > .ace-annotation-row { grid-template-columns: minmax(96px, 1fr) minmax(0, 236px); }
.ace-annotation-value-cell.is-compact { padding-left: 0; }
.ace-annotation-value-cell.is-compact .ace-annotation-reset { width: 14px; height: 18px; }
.ace-annotation-value-cell.is-compact.has-reset { padding-left: 14px; }
.ace-annotation-value-pair { display: grid; grid-template-columns: repeat(2, minmax(45px, 1fr)); gap: 4px; min-width: 0; }
.ace-annotation-value-pair .ace-annotation-value-cell.has-reset { padding-left: 22px; }
.ace-annotation-value-cell { position: relative; display: flex; align-items: center; gap: 6px; min-width: 0; width: 100%; padding-left: 0; }
.ace-annotation-value-cell.has-swatch, .ace-annotation-value-cell.has-reset { padding-left: 44px; }
.ace-annotation-reset { position: absolute; left: 0; top: 50%; display: none; align-items: center; justify-content: center; width: 20px; height: 20px; padding: 0; transform: translateY(-50%); border: 0; border-radius: 999px; background: transparent; color: var(--ace-fg-2); cursor: pointer; }
.ace-annotation-value-cell.has-reset .ace-annotation-reset { display: inline-flex; }
.ace-annotation-value-cell > .ace-annotation-color-swatch { position: absolute; left: 22px; top: 50%; transform: translateY(-50%); }
.ace-annotation-reset:hover { background: rgba(var(--ace-fg-rgb), 0.09); color: var(--ace-fg); }
)ACECSS" R"ACECSS(.ace-annotation-reset:focus-visible { outline: 2px solid var(--ace-accent, #3b82f6); outline-offset: 1px; }
.ace-annotation-value-box { display: flex; align-items: center; min-width: 0; width: 100%; height: 28px; border: 1px solid transparent; border-radius: 8px; background: rgba(var(--ace-fg-rgb), 0.05); }
.ace-annotation-value-box:focus-within { border-color: var(--ace-accent, #3b82f6); }
.ace-annotation-value-box > input { flex: 1 1 auto; min-width: 0; height: 100%; padding: 0 1px 0 8px; border: 0; background: transparent; color: var(--ace-fg); font-family: inherit; font-size: 13px; text-align: end; outline: none; appearance: textfield; -moz-appearance: textfield; }
.ace-annotation-value-box > input::-webkit-outer-spin-button, .ace-annotation-value-box > input::-webkit-inner-spin-button { margin: 0; -webkit-appearance: none; }
.ace-annotation-value-unit { flex: 0 0 auto; padding: 0 8px 0 1px; color: var(--ace-fg-2); font-family: inherit; font-size: 13px; line-height: 1.2; }
.ace-annotation-value-box.is-compact > input { padding: 0 0 0 6px; font-size: 12.5px; }
.ace-annotation-value-unit.is-compact { padding: 0 5px 0 1px; font-size: 12px; }
.ace-annotation-select-trigger { flex: 0 0 auto; display: inline-flex; align-items: center; justify-content: center; width: 28px; height: 26px; margin-right: 1px; padding: 0; border: 0; border-left: 1px solid var(--ace-border-soft); border-radius: 0 8px 8px 0; background: transparent; color: var(--ace-fg-2); cursor: pointer; }
.ace-annotation-select-trigger:hover, .ace-annotation-select-trigger[aria-expanded="true"] { background: rgba(var(--ace-fg-rgb), 0.08); color: var(--ace-fg); }
.ace-annotation-select-menu { position: absolute; z-index: 80; pointer-events: auto; display: flex; flex-direction: column; max-height: 220px; overflow-y: auto; padding: 4px; border: 1px solid var(--ace-border); border-radius: 12px; background: var(--ace-surface); box-shadow: 0 1px 2px rgba(0, 0, 0, 0.04), 0 8px 20px rgba(0, 0, 0, 0.12); }
.ace-annotation-select-option { display: flex; align-items: center; justify-content: space-between; gap: 8px; width: 100%; min-height: 28px; padding: 0 8px; border: 0; border-radius: 6px; background: transparent; color: var(--ace-fg); font: inherit; font-size: 13px; text-align: start; cursor: pointer; }
.ace-annotation-select-option > span { min-width: 0; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }
.ace-annotation-select-option:hover { background: rgba(var(--ace-fg-rgb), 0.07); }
.ace-annotation-select-option[aria-selected="true"] { color: var(--ace-accent, #3b82f6); }
.ace-annotation-color-swatch { -webkit-appearance: none; appearance: none; width: 16px; height: 16px; flex: 0 0 auto; padding: 0; border: 1px solid rgba(var(--ace-fg-rgb), 0.16); border-radius: 4px; background: transparent; overflow: hidden; cursor: pointer; }
.ace-annotation-color-swatch::-webkit-color-swatch-wrapper { padding: 0; }
.ace-annotation-color-swatch::-webkit-color-swatch { border: 0; border-radius: 3px; }
.ace-annotation-submit:disabled, .ace-annotation-cancel:disabled { opacity: 0.45; cursor: default; }
.ace-annotation-value-box.is-invalid { border-color: var(--ace-danger, #dc2626); }
.ace-annotation-card-error { flex: 0 0 auto; padding: 0 16px 8px; color: var(--ace-danger, #dc2626); font-size: 12px; line-height: 18px; overflow-wrap: anywhere; }
.ace-annotation-dialog-layer { position: absolute; inset: 0; z-index: 200; display: flex; align-items: center; justify-content: center; padding: 16px; background: rgba(0, 0, 0, 0.35); pointer-events: auto; }
.ace-annotation-dialog { width: 360px; max-width: 100%; max-height: 100%; overflow-y: auto; padding: 20px; border: 1px solid var(--ace-border); border-radius: 12px; background: var(--ace-surface); box-shadow: var(--ace-shadow-lg, 0 12px 32px rgba(0, 0, 0, 0.18)); outline: none; }
.ace-annotation-dialog h2 { color: var(--ace-fg); font-size: 15px; font-weight: 600; line-height: 1.5; }
.ace-annotation-dialog p { color: var(--ace-fg-2); font-size: var(--ace-font-size-13, 13px); line-height: 20px; }
.ace-annotation-dialog h2 + p { margin-top: 8px; }
.ace-annotation-dialog-actions { display: flex; justify-content: flex-end; gap: 8px; margin-top: 20px; }
.ace-annotation-dialog-actions button { height: 32px; padding: 0 12px; border: 1px solid var(--ace-border); border-radius: 8px; color: var(--ace-fg-2); font-size: var(--ace-font-size-13, 13px); line-height: 1.5; cursor: pointer; }
.ace-annotation-dialog-actions button:hover { background: var(--ace-surface-hi, rgba(var(--ace-fg-rgb), 0.06)); }
.ace-annotation-dialog-actions button.is-danger { border: 0; background: #e7000b; color: #fff; font-weight: 500; }
.ace-annotation-dialog-actions button.is-danger:hover { background: #fb2c36; }
.ace-annotation-dialog-actions button:focus-visible { outline: 2px solid var(--ace-accent, #3b82f6); outline-offset: 2px; }
`)ACECSS";

} // namespace acecode::desktop
