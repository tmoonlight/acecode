// 比较两份快照:哪几页变了。按页面在文件里的部件名对应,引擎给的编号带着位置、每次打开都不同。
const fingerprint = (slide) => JSON.stringify(slide).replaceAll(slide.id, '');

// 返回 [{ index, before }]:index 是现在第几页,before 是原来第几页,原来没有是 -1。
export function changedSlides(before, after) {
  const old = new Map(before.slides.map((slide, index) => [slide.sourcePartPath, { index, print: fingerprint(slide) }]));
  return after.slides.flatMap((slide, index) => {
    const known = old.get(slide.sourcePartPath);
    if (!known) return [{ index, before: -1 }];
    return known.print === fingerprint(slide) ? [] : [{ index, before: known.index }];
  });
}

export function allShapes(slide) {
  const out = [];
  const walk = (shape) => { out.push(shape); shape.children.forEach(walk); };
  slide.shapes.forEach(walk);
  return out;
}
