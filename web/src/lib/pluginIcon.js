// 插件自带图标的取图缓存。图按 blob 取回再转对象 URL:远程访问要带令牌头,<img src> 带不上。
// 同一个版本只取一次,来回切页面不重新取、不闪;版本变了(更新了插件)取新图。
// 换下来的旧地址不主动释放,可能还有页面正显示着它;一个图标最多 1 MB,更新插件又很少见。

export function createPluginIconCache({ read, createUrl = (blob) => URL.createObjectURL(blob) } = {}) {
  const entries = new Map(); // 插件名 -> { version, url, pending }

  const entryOf = (name, version) => {
    const entry = name && version ? entries.get(name) : null;
    return entry?.version === version ? entry : null;
  };

  return {
    // 已经取到的地址,没有时是空串。首次绘制就能用,不先画一下插头。
    peek: (name, version) => entryOf(name, version)?.url || '',

    // 总会得到结果:没有图标或取不到时是空串。失败不记住,下次再打开页面时重取。
    load(name, version) {
      if (!name || !version) return Promise.resolve('');
      const known = entryOf(name, version);
      if (known) return known.pending;
      const entry = { version, url: '', pending: null };
      entries.set(name, entry);
      entry.pending = Promise.resolve()
        .then(() => read(name, version))
        .then((blob) => { entry.url = createUrl(blob); return entry.url; })
        .catch(() => {
          if (entries.get(name) === entry) entries.delete(name);
          return '';
        });
      return entry.pending;
    },
  };
}
