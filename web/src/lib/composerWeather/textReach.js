// Whether composer text gets as far right as the weather corner. `room` is the
// width free of weather, `measure` the width of one line of text. Only the start
// of a long draft is measured: a long one is taken to reach.
const MAX_LINES = 8;        // the composer shows at most this many, then scrolls
const MAX_LINE_CHARS = 400;

export function textReaches(text, room, measure) {
  if (!text) return false;
  const lines = text.slice(0, MAX_LINES * MAX_LINE_CHARS).split('\n');
  if (lines.length > MAX_LINES) return true;
  return lines.some(line => line.length > MAX_LINE_CHARS || measure(line) > room);
}
