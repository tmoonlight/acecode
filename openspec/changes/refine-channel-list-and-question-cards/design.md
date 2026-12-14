# Design

## Context

通道命令共用 `paginate_rows`，文字与卡片通过 `page_first_row` 对齐。提问桥已按题提供布尔值 `multi_select`。出站队列在投递时读取当前连接的能力，卡片簿只保存 id 和类型供状态更新使用。

## Goals / Non-Goals

- 让上游按类型选择渲染器，并允许只支持一种题型。
- 保留既有卡片、答题格式、按钮失效校验及纯文字路径。长文本和自定义答案的限制不变。

## Decisions

- 只调整列表默认页大小，保留自定义页大小及全局序号。
- 主机在 `host_features` 声明 `split_question_cards`。按题生成 `question_single` 或 `question_multi`，卡片簿保留该类型。发送和更新都使用同一协商规则，以显式类型优先，其次为通用 `question`，最后使用已有文字回退。
- 旧插件使用 `cards: true` 时仍收到原有类型。新插件在数组中按需声明两种类型，可同时声明 `question` 以支持旧主机。

## Risks / Trade-offs

变更默认页大小会增加长列表的页数。用跨页切换、权限复查和全局编号测试防止漏项。通过混合题组、部分能力、旧插件和状态更新测试防止重复投递及旧按钮误答。
