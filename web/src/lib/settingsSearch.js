import { getSettingsNavItems } from './settingsNavigation.js';
import { sourceCatalogs } from '../i18n/sourceCatalog.generated.js';

// Labels are also the destination anchors. Both catalog languages remain searchable.
export function settingsSearchEntries(developerModeUnlocked = false) {
  const navItems = getSettingsNavItems(developerModeUnlocked);
  const fields = [
    ['general', '界面语言', 'language locale english chinese'],
    ['general', '工作模式', 'work mode coding daily 日常工作 用于编程 进度提示 工具前言 loading'],
    ['general', '显示预测消息', 'composer input predicted message prediction follow up suggestion next prompt tab 输入框 预测 推荐 下一条 建议'],
    ['general', '生成首页任务建议', 'home page task suggestions intent cards recent sessions token cost 首页 任务建议 卡片 意图 扣费'],
    ['general', '新会话沿用上次选择的模型', 'new session model last selected remember previous default model 新建会话 模型 上次 记住 默认模型'],
    ['general', '后续消息处理方式', 'composer input follow-up messages busy reply queue steer interject enter ctrl+enter cmd+enter 输入框 回复中 排队 插话 引导 排到回合结束'],
    ['general', '侧边聊天保留时间', 'side chat retention lifetime keep forever day half hour ttl 侧聊 保留 过期 永久 一天 半小时'],
    ['general', '打开任务完成通知', 'notification completion sound'],
    ['general', '新手指引', 'onboarding getting started tour'],
    ['general', '权限模式', 'permission approval sandbox'],
    ['general', '压缩图片', 'compress images image compression screenshot size bandwidth traffic 图片压缩 截图 流量 体积'],
    ['general', '子代理识图', 'vision subagent vision_analyze 看图 视觉 图片识别'],
    ['general', '可视化图表', 'inline visuals visualization chart diagram svg html interactive 可视化 图表 示意图 画图 交互'],
    ['general', '后台进程状态', 'background daemon process'],
    ['general', '关闭窗口时', 'close window tray exit'],
    ['general', '远程 Web 模式', 'remote web network port bind'],
    ['appearance', '主题', 'theme accent blue orange color'],
    ['appearance', '天气效果', 'weather effects rain snow sun cloud home session composer placement 天气 下雨 下雪 首页 会话页 显示位置'],
    ['appearance', '暗黑模式', 'dark light mode'],
    ['appearance', '字体大小', 'font size'],
    ['appearance', '显示任务时间', 'sidebar task time timestamp'],
    ['appearance', '消息自动折叠', '会话 conversation messages auto collapse fold expand tools'],
    ['appearance', '子代理头像', 'subagent sub-agent agent avatar portrait icon style petal flower geometric pixel 子代理 智能体 头像 图标 花瓣 几何图形 像素小人'],
    ['appearance', '首页', 'home page new task background wallpaper image icon logo size crop shape circle rounded title heading text custom follow theme workspace 首页 新建任务 背景 壁纸 图片 图标 尺寸 大小 裁切 圆形 圆角 标题 文字 文本 自定义 跟随主题 工作区'],
    ['shortcuts', '搜索快捷键', 'keyboard shortcuts hotkeys 快捷键 键盘 搜索 前进 后退 思维深度 Ctrl Alt Cmd Command Option ⌘'],
    ['config', '升级服务 URL', 'upgrade update service url'],
    ['config', '自动更新', 'automatic update upgrade'],
    ['config', '代理方式', 'network proxy system pac wpad auto detect manual direct off http socks socks5 网络 代理 系统代理 设置脚本 自动检测 手动 直连'],
    ['config', '代理地址', 'network proxy url address host port http socks socks5 网络 代理 地址 端口'],
    ['config', '不走代理的地址', 'no proxy bypass exclusions exceptions direct hosts 绕过 例外 直连 内网'],
    ['config', 'Skill 扫描路径', 'skill skills scan search paths directories 技能 扫描 搜索 路径 目录'],
    ['config', 'Python 工具', 'python uv ruff mypy path directory'],
    ['config', 'Node.js 工具', 'node nodejs npm pnpm tsx path directory'],
    ['config', 'C# 工具', 'csharp dotnet roslyn sdk path directory'],
    ['config', '终端类型', 'default terminal shell powershell pwsh cmd bash zsh fish'],
    ['config', '终端程序路径', 'terminal program executable path powershell pwsh'],
    ['config', '工作空间路径', 'workspace data directory path migrate backup'],
    ['personalization', '自定义指令', 'custom instructions prompt personalization'],
    ['personalization', '使用记忆', 'memory enable disable remember context tools 记忆开关'],
    ['personalization', '记忆摘要', 'memory summary consolidation extraction inbox idle 记忆整理 自动提炼'],
    ['personalization', '摘要模型', 'memory summary model 记忆摘要模型'],
    ['virtual-office', '开启桌面宠物', 'virtual office desktop pet 虚拟办公室 大眼回形针 Clippy rover 鲸鱼娘 whale 水晶球 crystal ball 显示 隐藏'],
    ['skills', '工作区 Skill 目录', 'workspace skill directory'],
    ['mcp', '服务器配置', 'mcp server config json'],
    ['channels', '发送每一步的回复', 'verbose 每一步 最后一条 回复 im channel 消息通道'],
    ['channels', 'QQ 机器人', 'qq bot 机器人 扫码 appid appsecret im channel 消息通道 连接 取消连接 owner approve revoke 机主 授权 审批 撤销'],
    ['channels', '微信', 'weixin wechat 微信 扫码 ilink 机器人 im channel 消息通道 连接 取消连接'],
    ['channels', '飞书', 'feishu lark 飞书 app id app secret 长连接 机器人 im channel 消息通道 连接 取消连接'],
    ['channels', '钉钉', 'dingtalk 钉钉 stream client id client secret 机器人 im channel 消息通道 连接 取消连接'],
    ['channels', 'Telegram', 'telegram bot token botfather 机器人 机主 im channel 消息通道 连接 取消连接 owner approve revoke 授权 审批 撤销'],
    ['channels', 'Discord', 'discord bot token 机器人 服务器 im channel 消息通道 连接 取消连接'],
    ['channels', 'LINE', 'line messaging api channel secret webhook cloudflared 机器人 im channel 消息通道 连接 取消连接'],
    ['tools', '内置工具', 'builtin tools'],
    ['tools', 'Agent 浏览器', 'agent browser'],
    ['tools', '保留 Cookie', 'agent browser cookie cookies keep sign in login session 登录 登录状态 记住登录 浏览器 网站数据 清除浏览数据 共享 按会话 退出时清除 until quit shared per session'],
    ['tools', 'iOS 模拟器', 'ios simulator iphone ipad xcode 模拟器 simctl device stream screenshot 设备 画面 帧率 画质'],
    ['tools', '电脑操控（实验性）', 'computer use experimental windows macos accessibility screen recording desktop mouse keyboard screenshot pointer cursor style theme color ace plain 指针 样式 主题色'],
    ['tools', '图像生成', 'image generation drawing'],
    ['tools', '语音识别', 'speech voice dictation microphone sensevoice whisper 录音 听写 麦克风 内网 地址 端口'],
    ['tools', '摘要生成', 'summary title generation local model 摘要模型 会话标题'],
    ['tools', '工具重写', 'tool rewrite rename alias audit'],
    ['security', '沙箱安全', 'sandbox security isolation network access'],
    ['security', '文件安全', 'file security allow deny list path whitelist blacklist'],
    ['security', '命令安全', 'command security prefix rules allow prompt forbidden'],
    ['security', '审计中心', 'audit log history export clear blocked'],
    ['migration', 'Claude Code', 'migrate migration import claude anthropic 迁移 导入 搬家 模型 mcp 会话 技能 命令'],
    ['migration', 'Codex', 'migrate migration import codex chatgpt openai 迁移 导入 搬家 模型 mcp 会话 技能 提示词'],
    ['migration', 'OpenCode', 'migrate migration import opencode 迁移 导入 搬家 模型 mcp 会话'],
    ['archived', '搜索已归档会话', 'archived sessions restore delete search sort workspace'],
    ['usage', 'Token 活动', 'daily weekly cumulative tokens usage statistics heatmap'],
    ['usage', '模型用量明细', 'model tokens usage'],
    ['usage', '工作区用量', 'workspace usage'],
    ['feedback', '反馈内容', 'feedback message bug'],
    ['about', '当前版本', 'version upgrade'],
    ['about', 'Web 核心', 'webview browser engine'],
  ];
  if (developerModeUnlocked) {
    fields.push(['developer', '允许多进程启动', 'developer multiple desktop instances processes']);
  }
  const all = [
    ...fields.map(([section, label, aliases], index) => ({ id: `setting-${index}`, section, label, aliases })),
    ...navItems.map((item) => ({ id: `section-${item.key}`, section: item.key, label: item.label, aliases: item.key })),
  ];
  const catalogs = Object.entries(sourceCatalogs['zh-CN']);
  return all.map((item) => {
    const source = catalogs.find(([key, zh]) => zh === item.label || sourceCatalogs['en-US'][key] === item.label);
    return { ...item, translations: source ? [source[1], sourceCatalogs['en-US'][source[0]]] : [],
      sectionLabel: navItems.find((nav) => nav.key === item.section)?.label || item.section };
  });
}

function normalize(value) {
  return String(value || '').normalize('NFKC').toLocaleLowerCase().replace(/[\s._-]+/gu, ' ').trim();
}

export function searchSettings(entries, query) {
  const needle = normalize(query);
  if (!needle) return [];
  const words = needle.split(/\s+/u);
  return entries.map((item) => {
    const labels = [item.label, ...(item.translations || [])].map(normalize);
    const text = normalize([item.label, item.sectionLabel, item.aliases, ...(item.translations || [])].join(' '));
    const score = labels.some((label) => label === needle) ? 100
      : labels.some((label) => label.startsWith(needle)) ? 80
      : labels.some((label) => label.includes(needle)) ? 60
      : words.every((word) => text.includes(word)) ? 20 : 0;
    return { item, score };
  }).filter((entry) => entry.score).sort((a, b) => b.score - a.score).map((entry) => entry.item);
}

// 全局搜索面板选中某条设置后,设置窗口要把同一条结果选成当前项。
// 先按 id 对齐(两边用同一份 settingsSearchEntries 生成,id 稳定),
// 开发者模式解锁状态不一致时 id 可能错位,退回 section+label 匹配;都找不到取 0。
export function settingsSearchResultIndex(results, target) {
  if (!Array.isArray(results) || results.length === 0 || !target) return 0;
  const byId = target.id ? results.findIndex((item) => item.id === target.id) : -1;
  if (byId >= 0) return byId;
  const byLabel = results.findIndex((item) => item.section === target.section && item.label === target.label);
  return byLabel >= 0 ? byLabel : 0;
}

// 按分区 + 标签找到一条设置(标签可以是中文原文或当前语言的译文)。
export function findSettingsSearchEntry(entries, { section = '', label = '' } = {}) {
  if (!Array.isArray(entries) || !label) return null;
  return entries.find((item) => (!section || item.section === section)
    && (item.label === label || (item.translations || []).includes(label))) || null;
}

export function locateSetting(root, result) {
  if (!root || !result) return null;
  const walker = root.ownerDocument.createTreeWalker(root, 4);
  const labels = [result.label, ...(result.translations || [])].map(normalize);
  let node;
  while ((node = walker.nextNode())) {
    const element = node.parentElement;
    if (!element || element.closest('select, option, button, textarea, [hidden]')) continue;
    if (labels.includes(normalize(node.textContent)) && element.getClientRects().length) return element;
  }
  return null;
}
