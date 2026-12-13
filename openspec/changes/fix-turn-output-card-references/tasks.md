# Tasks

## 1. 回合文件卡片

- [x] 1.1 先用三轮对话和混合引用覆盖误报，在旧实现上运行定向测试确认复现。
- [x] 1.2 逐路径核对本轮工具记录，更新卡片规则文档，运行 `node src/lib/turnOutputCards.test.js` 并回放三轮确认卡片数为 1、1、0。
- [x] 1.3 更新浏览器回归用例，运行 `pnpm test`、`pnpm build`、`node scripts/test-turn-output-cards.mjs`，核对实时与重载后的引用、卡片和变更列表。
