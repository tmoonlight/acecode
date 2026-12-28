// ACECode-authored outlines. Every symbol uses the same 20-unit optical grid.
const p = (d, attrs = {}) => ['path', { d, ...attrs }];
const r = (x, y, width, height, rx = 1.6, attrs = {}) => ['rect', { x, y, width, height, rx, ...attrs }];
const c = (cx, cy, radius, attrs = {}) => ['circle', { cx, cy, r: radius, ...attrs }];
const dot = (cx, cy, radius = .8) => c(cx, cy, radius, { fill: 'currentColor', stroke: 'none' });
const left = [p('M16.5 10H3.5M8.2 5.2 3.8 9.6Q3.4 10 3.8 10.4L8.2 14.8')];
const right = [p('M3.5 10H16.5M11.8 5.2 16.2 9.6Q16.6 10 16.2 10.4L11.8 14.8')];
const down = [p('m5.5 7.7 4.1 4.1q.4.4.8 0l4.1-4.1')];
const up = [p('m5.5 12.3 4.1-4.1q.4-.4.8 0l4.1 4.1')];
const panel = r(2.5, 3.5, 15, 13);
const panelLeft = [panel, p('M7.5 3.5v13')];
const panelRight = [panel, p('M12.5 3.5v13')];
const search = [c(8.7, 8.7, 5.9), p('m13 13 4.3 4.3')];
const ellipsis = [dot(4.5, 10), dot(10, 10), dot(15.5, 10)];
const goalReticle = [c(10, 10, 5.8), p('M10 2.5V5.2M10 14.8V17.5M2.5 10H5.2M14.8 10H17.5')];

function softPolygon(points, radius = .3) {
  return points.map(([x, y], index) => {
    const near = ([px, py]) => {
      const length = Math.hypot(px - x, py - y);
      const amount = Math.min(radius, length / 3) / length;
      return [x + (px - x) * amount, y + (py - y) * amount].map((value) => Number(value.toFixed(4)));
    };
    const a = near(points[(index + points.length - 1) % points.length]);
    const b = near(points[(index + 1) % points.length]);
    return `${index ? 'L' : 'M'}${a.join(' ')}Q${Number(x.toFixed(4))} ${Number(y.toFixed(4))} ${b.join(' ')}`;
  }).join('') + 'Z';
}

const swarmCenters = [[10, 10], [10, 5.7], [13.72, 7.85], [13.72, 12.15], [10, 14.3], [6.28, 12.15], [6.28, 7.85]];

export const controlIcons = {
  Microphone: [r(7, 2.5, 6, 10, 3), p('M4.5 9.5v.5a5.5 5.5 0 0 0 11 0v-.5M10 15.5v2M7.5 17.5h5')],
  Columns: [panel, p('M10 3.5v13')],
  Add: [p('M10 4v12M4 10h12')],
  AddFolder: [p('M8.5 17H3.8q-1.3 0-1.3-1.3V5.3Q2.5 4 3.8 4h4.3q.5 0 .8.4l1.1 1.7q.3.4.8.4h5.4q1.3 0 1.3 1.3v2.7'), p('M14 11.5v6M11 14.5h6')],
  ArrowLeft: left,
  ArrowRight: right,
  Backwards: left,
  BlankPage: [p('M5 3h6.9q.6 0 1 .4l3.2 3.2q.4.4.4 1v7.9q0 1.5-1.5 1.5H5q-1.5 0-1.5-1.5V4.5Q3.5 3 5 3ZM12.2 3.2v3.7q0 .9.9.9h3.2')],
  Check: [p('M4.5 10.2 8 13.5Q8.4 13.9 8.8 13.4L15.6 6.2')],
  ClearAll: [p('m3 4 3 3m0-3L3 7M9 5.5h8M3 11h14M3 16h14')],
  Close: [p('m5 5 10 10M15 5 5 15')],
  Copy: [r(6.5, 6.5, 10.5, 11), p('M12.5 3H4.6Q3 3 3 4.6v8')],
  Diff: [r(3, 3, 14, 14, 3.2), p('M10 5.9v4.8M7.6 8.3h4.8M7.6 13.7h4.8')],
  Delete: [p('M3.2 5.5h13.6M7 5.5V3.7q0-1.2 1.2-1.2h3.6Q13 2.5 13 3.7v1.8M4.8 5.5l.6 10.3q.1 1.7 1.7 1.7h5.8q1.6 0 1.7-1.7l.6-10.3M8 8.8v5.3M12 8.8v5.3')],
  Document: [p('M5.2 2.5h6.2q.6 0 1 .4l3.2 3.2q.4.4.4 1v8.9q0 1.5-1.5 1.5H5.2q-1.5 0-1.5-1.5V4q0-1.5 1.5-1.5ZM11.7 2.7v3.7q0 .9.9.9h3.2'), p('M6.8 10h6.4M6.8 13.2h5')],
  Edit: [p('m4 12.2 9.1-9.1q.8-.8 1.6 0l2.2 2.2q.8.8 0 1.6l-9.1 9.1q-.2.2-.6.3l-3.6.6q-.5.1-.4-.4l.5-3.7q.1-.4.3-.6ZM11.8 4.4l3.8 3.8')],
  EditWindow: [p('M8.8 3.5H4.1q-1.6 0-1.6 1.6v10.8q0 1.6 1.6 1.6h10.8q1.6 0 1.6-1.6v-5'), p('m8.2 10.2 7.1-7.1q.6-.6 1.2 0l1.4 1.4q.6.6 0 1.2l-7.1 7.1-3.1.6q-.4.1-.3-.3l.6-2.9ZM13.8 4.6l2.6 2.6')],
  Ellipsis: ellipsis,
  EllipsisVertical: [dot(10, 4.5), dot(10, 10), dot(10, 15.5)],
  ExpandDown: down,
  ExpandRight: [p('m7.7 5.5 4.1 4.1q.4.4 0 .8l-4.1 4.1')],
  ExpandUp: up,
  FolderClosed: [p('M3.8 4h4.3q.5 0 .8.4l1.1 1.7q.3.4.8.4h5.4q1.3 0 1.3 1.3v7.9q0 1.3-1.3 1.3H3.8q-1.3 0-1.3-1.3V5.3Q2.5 4 3.8 4Z')],
  FolderOpened: [p('M2.5 13.5V5.3Q2.5 4 3.8 4h4.3q.5 0 .8.4l1.1 1.7q.3.4.8.4h4.5Q16.5 6.5 16.5 8'), p('M5.5 9h11q1.1 0 .9 1.1l-1.3 5.8q-.2 1.1-1.4 1.1H3.7q-1.1 0-.9-1.1l1.3-5.8Q4.3 9 5.5 9Z')],
  GlyphDown: down,
  GlyphUp: up,
  LeftBar: panelLeft,
  List: [p('M7.5 5h9M7.5 10h9M7.5 15h9'), dot(3.5, 5, .65), dot(3.5, 10, .65), dot(3.5, 15, .65)],
  ListPanel: [p('M3 5h10M3 10h14M3 15h8')],
  // 属性:两个空心圆各带一条横线(摘要面板开关)。
  Properties: [c(5.5, 6.5, 2.2), p('M10.5 6.5h6.5'), c(5.5, 13.5, 2.2), p('M10.5 13.5h6.5')],
  NewSession: [p('M9 3.5H6.5q-3 0-3 3v7q0 3 3 3h7q3 0 3-3V11'), p('M7.4 10.3 13.8 3.9A1.6 1.6 0 0 1 16 6.1L9.6 12.5H7.9Q7.4 12.5 7.4 12Z')],
  OpenFile: [p('M8.5 17H5q-1.5 0-1.5-1.5V4q0-1.5 1.5-1.5h6.4q.6 0 1 .4l3.2 3.2q.4.4.4 1V8M11.5 2.8v3.6q0 .9.9.9h3.2'), c(12.4, 12.5, 3), p('m14.6 14.7 2.4 2.4')],
  PanelBottom: [panel, p('M2.5 12.5h15')],
  PanelBottomFilled: [panel, p('M2.5 12.5h15v2.4q0 1.6-1.6 1.6H4.1q-1.6 0-1.6-1.6Z', { fill: 'currentColor', stroke: 'none' }), p('M2.5 12.5h15')],
  PanelLeft: panelLeft,
  PanelLeftFilled: [panel, p('M4.1 3.5h3.4v13H4.1q-1.6 0-1.6-1.6V5.1q0-1.6 1.6-1.6Z', { fill: 'currentColor', stroke: 'none' }), p('M7.5 3.5v13')],
  PanelRight: panelRight,
  // 详情面板拉出成独立窗口 / 放回主窗口:方框里一个指向右上(拉出)或左下(放回)的箭头。
  WindowPopOut: [r(3, 3, 14, 14, 2.2), p('M7.5 12.5 12.5 7.5M8.3 7.5h4.2v4.2')],
  WindowDock: [r(3, 3, 14, 14, 2.2), p('M12.5 7.5 7.5 12.5M11.7 12.5H7.5V8.3')],
  PanelRightFilled: [panel, p('M12.5 3.5h3.4q1.6 0 1.6 1.6v9.8q0 1.6-1.6 1.6h-3.4Z', { fill: 'currentColor', stroke: 'none' }), p('M12.5 3.5v13')],
  Queue: [p('M3 4.5h9M3 9h7M3 13.5h4M16 4.5v9q0 2-2 2h-4m2.5-2.5L10 15.5l2.5 2.5')],
  Refresh: [p('M16.5 8a6.8 6.8 0 0 0-11.4-3.3L3 7M3 3.5V7h3.5M3.5 12a6.8 6.8 0 0 0 11.4 3.3L17 13M13.5 13H17v3.5')],
  RightBar: panelRight,
  Run: [p('M6 3.8q0-.8.7-.4l10 6q.9.6 0 1.2l-10 6q-.7.4-.7-.4Z')],
  Save: [p('M4.2 2.8h10q.5 0 .9.4l1.7 1.7q.4.4.4.9v10q0 1.4-1.4 1.4H4.2q-1.4 0-1.4-1.4V4.2q0-1.4 1.4-1.4ZM6 2.8v4.4q0 .8.8.8h6.4q.8 0 .8-.8V2.8M6 17.2V12q0-.8.8-.8h6.4q.8 0 .8.8v5.2M11.5 4.3v2.2')],
  ScreenFull: [p('M3 7.5V4q0-1 1-1h3.5M12.5 3H16q1 0 1 1v3.5M17 12.5V16q0 1-1 1h-3.5M7.5 17H4q-1 0-1-1v-3.5')],
  ScreenNormal: [p('M3 7.5h3.5q1 0 1-1V3M12.5 3v3.5q0 1 1 1H17M17 12.5h-3.5q-1 0-1 1V17M7.5 17v-3.5q0-1-1-1H3')],
  Search: search,
  Send: [p('M3.4 3.3 17 9.4q1.1.6 0 1.2L3.4 16.7q-.8.4-.6-.5l1.7-5.6q.2-.6 0-1.2L2.8 3.8q-.2-.9.6-.5ZM4.7 10h7')],
  Stop: [r(4, 4, 12, 12, 1.8)],
  StopFilled: [r(3, 3, 14, 14, 1, { fill: 'currentColor', stroke: 'none' })],
  TerminalReadWrite: [r(2.5, 4.5, 15, 11), p('m5.5 7.5 2.1 2.1q.4.4 0 .8l-2.1 2.1M10.5 12.5h4')],
  WorkspaceMenu: ellipsis,
  // Functional symbols formerly drawn locally in individual components.
  ArrowUp: [p('M10 16.5V3.5M5.2 8.2l4.4-4.4q.4-.4.8 0l4.4 4.4')],
  ArrowDown: [p('M10 3.5v13M5.2 11.8l4.4 4.4q.4.4.8 0l4.4-4.4')],
  ArrowUpRight: [p('M4.5 15.5 15.5 4.5M6.5 4.5h8q1 0 1 1v8')],
  Clock: [c(10, 10, 7.1), p('M10 5.8v3.7q0 .5.4.8l2.8 1.7')],
  Compact: [p('M3 8V5q0-1 1-1h3M13 4h3q1 0 1 1v3M17 12v3q0 1-1 1h-3M7 16H4q-1 0-1-1v-3M6.5 8l2 2-2 2M13.5 8l-2 2 2 2')],
  Download: [p('M10 2.8v9.7M6.5 9.5l3.1 3.1q.4.4.8 0l3.1-3.1M3 12.5v3q0 1.5 1.5 1.5h11q1.5 0 1.5-1.5v-3')],
  Goal: [
    ...goalReticle,
    dot(10, 10, .9),
  ],
  GoalBlocked: [
    ...goalReticle,
    p('M5.9 5.9L14.1 14.1'),
  ],
  GripVertical: [dot(7.5, 5, .7), dot(12.5, 5, .7), dot(7.5, 10, .7), dot(12.5, 10, .7), dot(7.5, 15, .7), dot(12.5, 15, .7)],
  MagicWand: [p('m3.1 15.1 8.3-8.3q.5-.5 1 0l.8.8q.5.5 0 1l-8.3 8.3q-.5.5-1 0l-.8-.8q-.5-.5 0-1ZM9.2 9l1.8 1.8M6 2.5v3M4.5 4h3M15 10.5v3M13.5 12h3M14 2l.5 1.5L16 4l-1.5.5L14 6l-.5-1.5L12 4l1.5-.5Z')],
  Maximize: [r(4, 4, 12, 12, 1.4)],
  Minimize: [p('M4 10h12')],
  Minus: [p('M4 10h12')],
  Pause: [r(5, 4, 3.2, 12, 1), r(11.8, 4, 3.2, 12, 1)],
  Restore: [r(3, 6.5, 10.5, 10.5, 1.4), p('M6.5 6.5V4.4Q6.5 3 7.9 3h7.7Q17 3 17 4.4v7.7q0 1.4-1.4 1.4h-2.1')],
  // Open box with an arrow leaving through the gap; box matches ChatBubble's width.
  Share: [p('M7 8H5Q3 8 3 10v5q0 2 2 2h10q2 0 2-2v-5q0-2-2-2h-2M10 12V3.2M7.8 5l1.8-1.8q.4-.4.8 0L12.2 5')],
  ShieldWarning: [p('M10 2.5Q6.8 4.7 3.5 5v4.1q0 5.1 6.5 8.4 6.5-3.3 6.5-8.4V5Q13.2 4.7 10 2.5ZM10 6.5v4.2'), dot(10, 13.5, .65)],
  Signal: [p('M4 15v-3M8 15V9M12 15V6M16 15V3')],
  Sliders: [p('M3 6.5h4.5M10.5 6.5H17M3 13.5h7.5M13.5 13.5H17'), c(9, 6.5, 1.6), c(12, 13.5, 1.6)],
  SortArrows: [p('M6.5 16V4M3 7.6l3.1-3.2q.4-.4.8 0L10 7.6M13.5 4v12M10 12.4l3.1 3.2q.4.4.8 0l3.1-3.2')],
  SortName: [p('M3 8.6 5.6 2.9 8.2 8.6M3.9 6.7h3.4M3.5 11.6h4.3L3.5 17.1h4.4M14 3.5v13M10.9 13.3l2.7 2.8q.4.4.8 0l2.7-2.8')],
  Sparkle: [p('M8 3.5q.6 4.9 5.5 5.5Q8.6 9.6 8 14.5 7.4 9.6 2.5 9 7.4 8.4 8 3.5ZM15 10q.4 3.1 3.5 3.5-3.1.4-3.5 3.5-.4-3.1-3.5-3.5 3.1-.4 3.5-3.5ZM15.5 2.5v4M13.5 4.5h4')],
  Swarm: swarmCenters.map(([x, y], index) => p(softPolygon(Array.from({ length: 6 }, (_, n) => [x + 2.35 * Math.cos(n * Math.PI / 3), y + 2.35 * Math.sin(n * Math.PI / 3)])), index === 0 ? { fill: 'currentColor', fillOpacity: .14 } : {})),
  Upload: [p('M10 12.5V2.8M6.5 6l3.1-3.1q.4-.4.8 0L13.5 6M3 12.5v3q0 1.5 1.5 1.5h11q1.5 0 1.5-1.5v-3')],
  User: [c(10, 6, 3.2), p('M3.5 17v-.9q0-4.1 6.5-4.1t6.5 4.1v.9')],
  ZoomIn: [...search, p('M8.7 5.8v5.8M5.8 8.7h5.8')],
  ZoomOut: [...search, p('M5.8 8.7h5.8')],
  // 幻灯片编辑器(docs/slides.md)。
  Slides: [p('M2.8 4h14.4M4.2 4v8.6h11.6V4M10 12.6v2.2M7 17.2l3-2.4 3 2.4M7.6 9.8V8M10 9.8V6.4M12.4 9.8V7.4')],
  Crop: [p('M5.5 2.5v10.2q0 1.8 1.8 1.8h10.2M2.500 5.500h10.200q1.800 0 1.800 1.800v10.200')],
  Table: [r(3, 3.5, 14, 13, 1.8), p('M3 8h14M3 12.300h14M8 3.500v13')],
  ChartColumn: [p('M3.500 3v12.200q0 1.300 1.300 1.300H17M7.500 13.500v-3.500M11 13.500V6M14.500 13.500V8.500')],
  ChartBar: [p('M3.500 3v12.200q0 1.300 1.300 1.300H17M6.500 5.500h5M6.500 9h8.500M6.500 12.500h3.500')],
  ChartLine: [p('M3.500 3v12.200q0 1.300 1.300 1.300H17M6.500 12l3-3.800 2.800 2.300 4-5')],
  ChartArea: [p('M3.500 3v12.200q0 1.300 1.300 1.300H17'), p('M6 13.800v-2.800l3.500-4 3 2.500 4-4v8.300Z', { fill: 'currentColor', fillOpacity: .14 })],
  ChartPie: [p('M10 3a7 7 0 1 0 7 7h-7Z'), p('M13 2.800A7 7 0 0 1 17.200 7H13Z')],
  ChartDoughnut: [c(10, 10, 7), c(10, 10, 3), p('M10 3v4M16 13.600l-3.400-2')],
  FlipHorizontal: [p('M10 3v14M7.500 5.500v9h-5ZM12.500 5.500v9h5Z')],
  FlipVertical: [p('M3 10h14M5.500 7.500h9v-5ZM5.500 12.500h9v5Z')],
  PlaySlides: [r(2.800, 3.800, 14.400, 10, 1.600), p('M8.600 6.800v4l3.500-2ZM7 16.800h6')],
  Undo: [p('M6.8 4.2 3.5 7.5l3.3 3.3M3.8 7.5h7.9a4.4 4.4 0 0 1 0 8.8H8')],
  Redo: [p('M13.2 4.2l3.3 3.3-3.3 3.3M16.2 7.5H8.3a4.4 4.4 0 0 0 0 8.8H12')],
  TextBox: [r(3, 3.5, 14, 13, 1.8), p('M7 8V7h6v1M10 7v6.2M8.8 13.2h2.4')],
  Shapes: [r(3, 9, 8, 8, 1.4), p('M8.4 6.4a4.3 4.3 0 1 1 5.2 5.2')],
  SlideNotes: [r(3, 3.5, 14, 8.5, 1.6), p('M4 14.6h12M4 17h7.5')],
  BringToFront: [r(3, 3, 9, 9, 1.6, { fill: 'currentColor', fillOpacity: .14 }), p('M14.5 8h.9q1.600 0 1.600 1.600v5.800q0 1.600-1.600 1.600H9.600Q8 17 8 15.400v-.9')],
  SendToBack: [p('M8 5.500h-.9M12 8.500V4.600Q12 3 10.400 3H4.600Q3 3 3 4.600v5.800Q3 12 4.600 12h.9'), r(8, 8, 9, 9, 1.6)],
  ObjectAlignLeft: [p('M3.500 3v14'), r(6.5, 5, 10, 3.6, 1), r(6.5, 11.4, 6, 3.6, 1)],
  ObjectAlignCenter: [p('M10 3v2M10 8.600v2.800M10 15v2'), r(4, 5, 12, 3.6, 1), r(6.5, 11.4, 7, 3.6, 1)],
  ObjectAlignRight: [p('M16.500 3v14'), r(3.5, 5, 10, 3.6, 1), r(7.5, 11.4, 6, 3.6, 1)],
  ObjectAlignTop: [p('M3 3.500h14'), r(5, 6.5, 3.6, 10, 1), r(11.4, 6.5, 3.6, 6, 1)],
  ObjectAlignMiddle: [p('M3 10h2M8.600 10h2.800M15 10h2'), r(5, 4, 3.6, 12, 1), r(11.4, 6.5, 3.6, 7, 1)],
  ObjectAlignBottom: [p('M3 16.500h14'), r(5, 3.5, 3.6, 10, 1), r(11.4, 7.5, 3.6, 6, 1)],
  DistributeHorizontal: [p('M3.500 3.500v13M16.500 3.500v13'), r(8, 6, 4, 8, 1)],
  DistributeVertical: [p('M3.500 3.500h13M3.500 16.500h13'), r(6, 8, 8, 4, 1)],
  ShapeRectangle: [r(3, 5, 14, 10, 0.6)],
  ShapeRounded: [r(3, 5, 14, 10, 3)],
  ShapeEllipse: [p('M10 4.500c3.900 0 7 2.500 7 5.500s-3.100 5.500-7 5.500S3 13 3 10s3.100-5.500 7-5.500Z')],
  ShapeTriangle: [p('M10 4 17 16H3Z')],
  ShapeDiamond: [p('M10 3l7 7-7 7-7-7Z')],
  ShapeArrow: [p('M3 8h7.500V4.800L17 10l-6.500 5.200V12H3Z')],
  ShapeChevron: [p('M3 5h9.500l4.500 5-4.500 5H3l4.500-5Z')],
  ShapeStar: [p('M10 3l2.100 4.700 5.100.5-3.800 3.400 1.100 5L10 14l-4.500 2.600 1.100-5L2.800 8.200l5.100-.5Z')],
  CommentAdd: [p('M10.800 3.800H5Q3 3.800 3 5.800v6.400q0 2 2 2h.700v2.900l3.600-2.900H15q2 0 2-2V9.200M15.200 2.300v5M12.700 4.800h5M6.200 7.800h4.300M6.200 10.800h7.300')],
  Compare: [p('M7.800 4H5Q3 4 3 6v8q0 2 2 2h2.800M10 2.500v15'), p('M12.200 4H15q2 0 2 2v8q0 2-2 2h-2.800Z', { fill: 'currentColor' })],
  // HTML visual editing toolbar. Colour glyphs keep y > 13.5 empty for the swatch bar drawn by the component.
  TextBold: [p('M5.8 3.5h4.7a3.1 3.1 0 0 1 0 6.2H5.8h5.5a3.4 3.4 0 0 1 0 6.8H5.8ZM7.1 3.5v13')],
  TextItalic: [p('M8.6 3.5h6M5.4 16.5h6M11.6 3.5 8.4 16.5')],
  TextUnderline: [p('M6 3.2v6.3a4 4 0 0 0 8 0V3.2M4.5 16.8h11')],
  TextStrikethrough: [p('M14.2 6.6C14 4.6 12.4 3.5 10 3.5 7.6 3.5 6 4.7 6 6.6c0 1.2.6 2.1 1.7 2.7M5.8 13.4c.2 2 1.8 3.1 4.2 3.1s4.2-1.2 4.2-3.2c0-1.1-.5-2-1.5-2.6M3.5 10h13')],
  Link: [p('M9.05 10.95a2.7 2.7 0 0 0 3.82 0l3.68-3.68a2.7 2.7 0 0 0-3.82-3.82l-1.5 1.5M10.95 9.05a2.7 2.7 0 0 0-3.82 0l-3.68 3.68a2.7 2.7 0 0 0 3.82 3.82l1.5-1.5')],
  AlignLeft: [p('M3 4.5h14M3 8.2h9M3 11.8h14M3 15.5h9')],
  AlignCenter: [p('M3 4.5h14M5.5 8.2h9M3 11.8h14M5.5 15.5h9')],
  AlignRight: [p('M3 4.5h14M8 8.2h9M3 11.8h14M8 15.5h9')],
  AlignJustify: [p('M3 4.5h14M3 8.2h14M3 11.8h14M3 15.5h14')],
  // 单元格的数据类型(lib/documents/numberFormats.js)。
  FormatGeneral: [r(2.8, 4.8, 14.4, 10.4, 1.8), p('M6.4 10h7.2')],
  FormatNumber: [p('M8.2 3.5 6.6 16.5M13.4 3.5l-1.600 13M3.800 7.600h13M3.200 12.400h13')],
  FormatThousands: [r(2.6, 5, 5, 8, 2.5), r(12.4, 5, 5, 8, 2.5), p('M10.400 12.400v.6q0 1.600-1.200 2.500')],
  FormatCurrency: [p('M5 3.500l5 6.500 5-6.500M10 10v6.500M6.200 10.400h7.600M6.200 13.400h7.600')],
  FormatPercent: [p('M15 4.500 5 15.500'), c(6.2, 6.2, 2.4), c(13.8, 13.8, 2.4)],
  FormatText: [p('M4.500 6.200V4h11v2.200M10 4v12M7.800 16h4.400')],
  Calendar: [r(3, 4.2, 14, 12.8, 1.8), p('M3 8.200h14M6.800 2.700v3M13.200 2.700v3'), dot(7, 12.400), dot(10, 12.400), dot(13, 12.400)],
  TextColor: [p('M5.6 13 9.6 3.3q.4-.8.8 0L14.4 13M7.1 9.5h5.8')],
  FillColor: [p('M9.15 4.05 13.05 7.95q.35.35 0 .7L9.15 12.55q-.35.35-.7 0L4.55 8.65q-.35-.35 0-.7L8.45 4.05q.35-.35.7 0ZM7 2.2l1.6 1.6M4.6 8.3h8.4'), p('M15.9 9.6q1.3 1.6 1.3 2.3a1.3 1.3 0 0 1-2.6 0q0-.7 1.3-2.3Z')],
  BorderColor: [r(4.75, 2.5, 10.5, 10.5, 2), r(7.75, 5.5, 4.5, 4.5, .6)],
  BorderWidth: [p('M3 4.5h14'), r(3, 8.2, 14, 1.2, .3, { fill: 'currentColor' }), r(3, 13, 14, 2.6, .5, { fill: 'currentColor' })],
  CornerRadius: [p('M3.5 16.5V10.5q0-7 7-7h6'), dot(16.5, 10.5, .7), dot(16.5, 16.5, .7), dot(10.5, 16.5, .7)],
  TextEdit: [p('M3 5.5h7.5M6.75 5.5v9'), p('M12 3q2.5 0 2.5 2v10q0 2-2.5 2M17 3q-2.5 0-2.5 2M14.5 15q0 2 2.5 2')],
  ImageReplace: [p('M17.5 8.5V5.1q0-1.6-1.6-1.6H4.1q-1.6 0-1.6 1.6v9.8q0 1.6 1.6 1.6h4.6'), c(6.6, 7.4, 1.3), p('M2.8 13.9l3.2-3q.7-.6 1.4 0l1.9 1.8'), p('M11 12.3h6.5M15.6 10.4l1.9 1.9M17.5 15.7H11M12.9 17.6 11 15.7')],
  PageEdit: [p('M9.5 3.5H5.1q-2.6 0-2.6 2.6v8.8q0 2.6 2.6 2.6h8.8q2.6 0 2.6-2.6v-4.4'), p('m8.6 9.6 6.6-6.6q.7-.7 1.4 0l.9.9q.7.7 0 1.4l-6.6 6.6q-.2.2-.6.3l-2.3.5q-.5.1-.4-.4l.5-2.3q.1-.3.5-.4Z'), p('M6.3 14.6h6.4')],
  // HTML 预览里拖出来的「选区」:取景框的四个角 + 中心点。
  RegionSelect: [p('M3.5 7.2V5.1q0-1.6 1.6-1.6h2.1M12.8 3.5h2.1q1.6 0 1.6 1.6v2.1M16.5 12.8v2.1q0 1.6-1.6 1.6h-2.1M7.2 16.5H5.1q-1.6 0-1.6-1.6v-2.1'), dot(10, 10, 1.6)],
};
