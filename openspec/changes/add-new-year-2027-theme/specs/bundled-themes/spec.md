## ADDED Requirements

### Requirement: 打包的主题不需要下载

系统 SHALL 把 `new-year-2027` 作为内置主题提供，离线时也能选用，SHALL NOT 为它显示下载、安装、导出或删除操作，也 SHALL NOT 把它列入线上主题目录。

#### Scenario: 离线选择
- **WHEN** 用户在没有网络时点选元旦主题卡片
- **THEN** 主题立即生效并保存

### Requirement: 主题自带的首页动画

启用元旦主题时，首页 SHALL 播放主题动画，且 SHALL NOT 受「天气效果」开关和系统「减少动态效果」设置影响。用户使用自定义首页背景时 SHALL NOT 播放。

#### Scenario: 关闭天气效果
- **WHEN** 「天气效果」关闭且正在使用元旦主题
- **THEN** 首页动画照常播放，首页不显示天气

#### Scenario: 离开首页
- **WHEN** 用户进入会话、设置，或窗口不可见
- **THEN** 动画停止绘制，回到首页后继续，不重播开场

#### Scenario: 无法使用 WebGL 2
- **WHEN** 浏览器无法创建 WebGL 2 上下文
- **THEN** 显示静态壁纸，首页其它功能不受影响
