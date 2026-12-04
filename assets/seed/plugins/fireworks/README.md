# 烟花：ACECode 示例插件

这个插件随 ACECode 预装，用来演示一个插件由哪几部分组成。它只做一件事：你发起的一轮对话结束时，在窗口上放一场烟花。

## 打开烟花

设置 > 集成 > 插件，点开「烟花」，打开「每轮结束放烟花」。

这个开关是插件自己声明的选项（`userConfig`），和插件的启用开关是两回事：插件启用但选项关着时，什么都不会发生。

## 目录结构

```
fireworks/
├── .acecode-plugin/
│   └── plugin.json        插件说明文件
├── effects/
│   └── fireworks.html     特效页面
└── README.md              本文件
```

### plugin.json

- `name`：插件名，也是命名空间前缀。小写字母、数字、连字符。
- `userConfig`：插件的选项，写法与 Claude Code 相同。这里声明了一个布尔选项 `celebrate`，默认关。
- `effects`：ACECode 独有的字段，只在 `.acecode-plugin/plugin.json` 里生效。
  - `page`：插件目录里的一个 HTML 文件。
  - `on`：什么时候播放。目前只支持 `Stop`，指你发起的一轮对话结束。
  - `durationMs`：播放多久，500 到 15000 毫秒。
  - `option`：由哪个布尔选项控制。不写就是始终播放。

### fireworks.html

一个独立的网页，脚本和样式都写在文件里。ACECode 把它放进一个盖满窗口、点击穿透的隔离框里播放，到时间后移除。隔离框只允许运行脚本：页面不能联网、不能读写 ACECode 的数据，也拦不住你的鼠标。

## 自己做一个

1. 复制这个文件夹，改掉 `plugin.json` 里的 `name`。
2. 改 `effects/fireworks.html`，或者换成别的组件：技能放 `skills/<名字>/SKILL.md`，命令放 `commands/<名字>.md`，钩子放 `hooks/hooks.json`，MCP 服务器放 `.mcp.json`。
3. 检查并试用：

   ```bash
   acecode plugin validate ./my-plugin
   acecode plugin add ./my-plugin
   ```

也可以直接让 ACECode 用内置技能 `plugin-creator` 帮你生成。完整说明见 ACECode 仓库的 `docs/plugins.md`。
