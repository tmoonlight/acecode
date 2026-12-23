import { readCppSource } from './cppSourcePaths.testHelper.js';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const source = (relativePath) => fs.readFileSync(path.resolve(here, relativePath), 'utf8');

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

run('main installs startup bootstrap and FCP reporting before React mount', () => {
  const main = source('../main.jsx');
  const reportIndex = main.indexOf("reportDesktopStartupMilestone('web_bootstrap')");
  const paintIndex = main.indexOf('installDesktopStartupPaintReporter()');
  const mountIndex = main.indexOf("createRoot(document.getElementById('root'))");
  assert.ok(reportIndex > 0 && reportIndex < mountIndex);
  assert.ok(paintIndex > reportIndex && paintIndex < mountIndex);
});

run('App subscribes to native progress and renders a Desktop-only logo status screen', () => {
  const app = source('../App.jsx');
  assert.match(app, /initialDesktopStartupProgress\(\)/);
  assert.match(app, /subscribeDesktopStartupProgress\(handleProgress\)/);
  assert.match(app, /desktopModeRef\.current === 'shell'/);
  assert.match(app, /data-desktop-startup-screen="true"/);
  assert.match(app, /<InteractiveHomeLogo[\s\S]*?enabled=\{false\}/);
  assert.match(app, /reportDesktopStartupMilestone\('daemon_connecting'\)/);
  assert.match(app, /reportDesktopStartupMilestone\('daemon_connected'\)/);
  assert.match(app, /reportDesktopStartupMilestone\('ui_ready'\)/);
});

run('startup status stays in the checking screen and never enters the main ChatView', () => {
  const app = source('../App.jsx');
  const chat = source('../components/ChatView.jsx');
  const styles = source('../styles/globals.css');
  assert.match(styles, /\.ace-desktop-startup-screen\s*\{/);
  assert.doesNotMatch(app, /desktopStartupStatus=\{desktopStartupStatus\}/);
  assert.doesNotMatch(chat, /desktopStartupStatus|data-desktop-startup-status/);
  assert.doesNotMatch(styles, /\.ace-home-startup-status|\.ace-desktop-startup-elapsed/);
  assert.doesNotMatch(app, /formatDesktopStartupElapsed|DESKTOP_STARTUP_TERMINAL_VISIBLE_MS/);
});

run('startup status uses a scoped Windows UI font and subpixel rasterization', () => {
  const styles = source('../styles/globals.css');
  const statusBlock = styles.match(/\.ace-desktop-startup-status\s*\{([\s\S]*?)\}/)?.[1] || '';
  assert.match(statusBlock, /font-family:\s*"Segoe UI Variable Text", "Microsoft YaHei UI"/);
  assert.match(statusBlock, /font-size:\s*14px;/);
  assert.match(statusBlock, /-webkit-font-smoothing:\s*subpixel-antialiased;/);
  assert.match(statusBlock, /text-rendering:\s*auto;/);
});

run('native splash composites grayscale text coverage and never formats visible time', () => {
  const splash = readCppSource('desktop/splash_screen.cpp');
  assert.match(splash, /ANTIALIASED_QUALITY/);
  assert.match(splash, /composite_grayscale_text\(/);
  assert.match(splash, /premultiplied_bgra\(/);
  assert.doesNotMatch(splash, /CLEARTYPE_QUALITY|format_status_text|setprecision/);
});

run('native bridge injects snapshots and keeps pageReady as the visibility gate', () => {
  const nativeMain = readCppSource('desktop/main.cpp');
  const progressHeader = readCppSource('desktop/startup_progress.hpp');
  assert.match(nativeMain, /window\.__ACECODE_DESKTOP_STARTUP__/);
  assert.match(nativeMain, /aceDesktop_reportStartupMilestone/);
  assert.match(nativeMain, /kDesktopStartupProgressEvent/);
  assert.match(progressHeader, /acecode:desktop-startup-progress/);
  assert.match(
    nativeMain,
    /host\.bind\("aceDesktop_pageReady"[\s\S]*?mark_startup\("dom_ready", "frontend"\)[\s\S]*?close_splash_once\(\)/,
  );
});

// 场景:Wayland 忽略窗口透明度,主窗口启动时只能真正隐藏,WebKitGTK 因此不出动画帧,只等 requestAnimationFrame 会一直不显示窗口。
// 期望:只有 Linux 上页面确实隐藏时才多一个 120 毫秒的兜底定时器;其余情况(Windows / macOS / X11)要等画完再显示。
// X11 必须保持映射、只设成全透明:实测取消映射后再显示,网页不再重绘,永久停在加载遮罩,窗口也不居中。
run('hidden Linux startup windows still report readiness without animation frames', () => {
  const nativeMain = readCppSource('desktop/main.cpp');
  assert.match(
    nativeMain,
    /var readySent = false;[\s\S]*?requestAnimationFrame\(function \(\) \{[\s\S]*?setTimeout\(send, 40\);[\s\S]*?if \(window\.__ACECODE_OS__ === 'linux' && document\.hidden\) setTimeout\(send, 120\);/,
  );
  assert.equal(nativeMain.split('setTimeout(send, 120)').length, 2);
  const host = readCppSource('desktop/web_host.cpp');
  assert.match(host, /startup_mode == StartupWindowMode::OffscreenUntilReady[\s\S]*?conceal_linux_startup_window\(widget\);/);
  assert.match(
    readCppSource('desktop/linux_desktop.cpp'),
    /void conceal_linux_startup_window[\s\S]*?if \(linux_display_supports_window_position\([^\n]*\) \{\s*gtk_widget_set_opacity\(widget, 0\.0\);\s*\} else \{\s*gtk_widget_hide\(widget\);/,
  );
  assert.match(host, /gtk_widget_set_opacity\(GTK_WIDGET\(window\.value\(\)\), 1\.0\);[\s\S]*?api\.widget_show/);
});

run('Linux splash hides Wayland server-side decorations', () => {
  const splash = readCppSource('desktop/splash_screen.cpp');
  assert.match(
    splash,
    /gtk_window_set_decorated\(GTK_WINDOW\(window\), FALSE\);[\s\S]*?GDK_IS_WAYLAND_DISPLAY\(display\)[\s\S]*?gtk_widget_set_no_show_all\(titlebar, TRUE\)[\s\S]*?gtk_window_set_titlebar\(GTK_WINDOW\(window\), titlebar\);/,
  );
});

run('legacy run diagnostics start off the UI thread after the one-shot splash handoff', () => {
  const main = readCppSource('desktop/main.cpp');
  const startup = main.slice(main.indexOf('mark_startup("workspace_scan_begin")'));
  assert.equal(startup.match(/log_legacy_workspace_run_dirs\(/g)?.length, 1);
  assert.match(startup, /registry\.scan\(proj_dir\);\s*mark_startup\("workspace_scan_end"\)/);
  assert.match(startup, /auto close_splash_once[\s\S]*?compare_exchange_strong[\s\S]*?splash\.finish\([\s\S]*?acecode::JoiningThread\(\[proj_dir\][\s\S]*?log_legacy_workspace_run_dirs\(proj_dir, stop\)/);
  assert.match(startup, /host\.run\(\);\s*legacy_run_diagnostics\.request_stop\(\)/);
});
