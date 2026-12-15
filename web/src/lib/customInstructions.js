// 设置 > 个性化 > 自定义指令:GET/PUT /api/config/custom-instructions 的返回整形。
// 旧版 daemon 不返回 enabled,按开启处理(旧版本来就一直注入)。
export function normalizeCustomInstructions(cfg, fallbackEnabled = true) {
  return {
    text: typeof cfg?.text === 'string' ? cfg.text : '',
    enabled: typeof cfg?.enabled === 'boolean' ? cfg.enabled : fallbackEnabled !== false,
  };
}
