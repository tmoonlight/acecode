# 首页输入框的实时天气

新建任务首页的输入框(hero)按外面的真实天气显示七种效果之一:晴、多云、小雨、中雨、大雨、雷雨、雪。
会话页底部的输入框不显示。设置 > 外观 >「动态效果」关掉后既不显示,也不请求天气。鼠标移到输入框上时右上角有「隐藏天气」,点了就是把这个开关关掉(随外观偏好存进 daemon,经 `lib/composerWeatherHide.js` 的事件交给 App 的 `changeAppearance`),并提示去外观里重新打开。

## 数据

- `GET /api/weather`(`src/apps/web/routes/routes_weather.cpp`,协议见 [daemon-api.md](daemon-api.md) 的「主页天气」)。
- daemon 侧在 `src/adapters/weather/weather_client.cpp`:按出口 IP 定位(geojs,失败用 ipwho.is),再向 Open-Meteo 取
  当前 WMO 天气代码。走 VPN 或代理时定位到的是出口所在地,这是按 IP 定位的固有限制(用户选的方案)。
- 潜规则:本机任一网卡地址在 `10.113.0.0/16` 时位置固定为深圳南山区(22.53, 113.93),不请求定位服务
  (`preset_location`,网卡地址由 `network/interface_addresses` 列出)。这个位置不写进缓存,电脑离开该网段后下一次照常按 IP 查。
- 缓存在 `state.json` 的 `weather` 段,所有工作区的 daemon 共用:位置 6 小时、天气 15 分钟,一次失败后 5 分钟不重试,
  期间可返回 2 小时内的旧结果。坐标落盘和发出前都只保留两位小数。
- 网络用 `network::proxy_options_for`,不带保存的代理凭据,撞到 407 也不弹登录框。
- 前端 `web/src/lib/useLiveWeather.js` 每 15 分钟问一次,**任何失败都静默**(旧 daemon 没有这个接口会 404,
  内网会 503);`web/src/lib/weatherScene.js` 把代码映射成场景,表外代码不显示任何效果。

## 绘制

- `web/src/components/ComposerWeatherEffect.jsx` 挂在 InputBar 的 hero 卡片里,绘制代码
  `web/src/lib/composerWeather/` 与贴图 `web/src/assets/weather/` 按需加载(贴图是 Codex 生成后抠的透明 WebP,
  daemon 的静态资源类型表要认 `.webp`)。
- 四层画布:卡片后面的大背景层(光、天色、云、雷雨乌云)、卡片上方的一条(雨丝、雪、顶边的水膜 / 积雪)、
  卡片表面(水珠、霜、云影,打字时淡出)、卡片下方(滴落的水)。
- **背景层不放在卡片里**,而是挂到 `.ace-home-composer` 上、`z-index: 0`:卡片外层 `.ace-inputbar-hero`
  自带 `z-index: 30`(给输入框的菜单用),放在里面会盖住首页标题和 logo。标题和 logo 为此设了 `z-index: 1`。
- 背景层的外延按首页滚动区域(`overflow` 会裁切)实际留出的空间算,上方最多 300px、左右最多 180px,不往卡片下方延伸
  (下面是项目行和任务建议卡片),四边都慢慢淡出,任何效果都不能出现直线切边。
- 晴天:蓝天块(左右对称)+ 完整露出的白太阳 + 泛光 + 很淡且明暗不均的晕环 + 沿「太阳 → 鼠标」排开的镜头光斑;
  不要黄色阳光、不要手电筒式的方向光柱。多云:照片级半透明积云,没有阳光,点击会化开消散;深色下云要压暗,
  否则浅色标题压在白云上看不清。雨:水珠悬停会抖、点击会掉。
- 鼠标监听只挂在首页滚动区域上,指针在按钮、输入框、菜单等控件上时不响应。
- 晴、多云、雪每秒 30 帧,雨 60 帧;页面隐藏或输入框滚出视野时停画;**始终播放,不理会系统的「减少动态效果」**(远程桌面会话也会报这个),要停只能关「动态效果」。晴天输入框里有文字时,斜穿输入框的那串镜头光斑淡出(免得压在字上),清空后淡回。
