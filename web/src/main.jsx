import { lazy, StrictMode, Suspense } from 'react';
import { createRoot } from 'react-dom/client';
import { ThemeProvider } from './theme.jsx';
import { App } from './App.jsx';
import { PanelWindowApp } from './PanelWindowApp.jsx';
import { MermaidPreviewHost } from './components/MermaidPreviewHost.jsx';
import { FullscreenHeatWave } from './components/FullscreenHeatWave.jsx';
import { DesktopZoomIndicator } from './components/DesktopZoomIndicator.jsx';
import { RootErrorBoundary } from './components/RootErrorBoundary.jsx';
import { installBrowserDefaultGuards } from './lib/browserDefaults.js';
import { installDesktopZoom } from './lib/desktopZoom.js';
import { installMermaidRenderer } from './lib/mermaidRenderer.js';
import { installWebappCompatFlag } from './lib/desktopShellMode.js';
import { installBackBridge } from './lib/mobileShell.js';
import { installPanelAgentBrowserBridge } from './lib/panelAgentBrowserBridge.js';
import { installPanelWindowFlag } from './lib/panelWindow.js';
import { audienceShowId } from './lib/slides/showChannel.js';
import {
  installDesktopStartupPaintReporter,
  reportDesktopStartupMilestone,
} from './lib/desktopStartupProgress.js';
import { i18n, tr } from './i18n/index.js';
import './styles/globals.css';

// 放映的观众窗口也是这个入口(地址带 ace_show=1),只挂一块画面。
const SlideShowWindow = lazy(() => import('./components/slides/SlideShowWindow.jsx'));
const showId = audienceShowId(window.location.search);

installBrowserDefaultGuards(window, { onZoomWheel: installDesktopZoom(window) });
installMermaidRenderer();
// 安卓 App 的返回键先问网页有没有要关的浮层(window.__aceHandleBack)。
installBackBridge(window);
reportDesktopStartupMilestone('web_bootstrap');
installDesktopStartupPaintReporter();

// 必须在 React mount 前安装:DesktopContextMenu 等组件 mount 时即读取该标志。
// 固化到 sessionStorage 后,后续 replaceState 抹掉 query 也不影响识别。
// 详情面板被拉出成独立窗口时,新窗口里加载的也是这个入口(地址带 ace_panel=),
// 挂的是只有面板的那个小外壳。
const panelWindowHostId = showId ? '' : installPanelWindowFlag();
// 面板窗口里的浏览器页签经桌面壳转给主窗口的内嵌浏览器 binding(桌面壳不支持时什么都不做)。
if (panelWindowHostId) installPanelAgentBrowserBridge();
if (installWebappCompatFlag() && !panelWindowHostId && !showId) {
  const updateCompatibilityTitle = () => {
    document.title = tr('app.compatibilityTitle');
  };
  updateCompatibilityTitle();
  i18n.on('languageChanged', updateCompatibilityTitle);
}

let content = panelWindowHostId ? <PanelWindowApp hostId={panelWindowHostId} /> : <App />;
if (showId) content = <Suspense fallback={null}><SlideShowWindow showId={showId} /></Suspense>;
const mainWindow = !panelWindowHostId && !showId;

createRoot(document.getElementById('root')).render(
  <StrictMode>
    <RootErrorBoundary>
      <ThemeProvider>
        {content}
        <MermaidPreviewHost />
        {mainWindow && <FullscreenHeatWave />}
        {mainWindow && <DesktopZoomIndicator />}
      </ThemeProvider>
    </RootErrorBoundary>
  </StrictMode>,
);
