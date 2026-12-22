# 需要本机装有 Office 和 pywin32。用本机 Word / Excel 打开目录里每个文件,与旁边 .json 里我们自己读到的内容逐项比对。
# 用法:office_compare.py <目录> word|excel [起始 步长](可分几份并行)
import sys; sys.stdout.reconfigure(encoding='utf-8')
import os, glob, json, re, win32com.client as w
folder, kind = os.path.abspath(sys.argv[1]), sys.argv[2]
start, step = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (0, 1)
paths = sorted(glob.glob(os.path.join(folder, '*.docx' if kind == 'word' else '*.xls[xm]')))[start::step]
bad = 0
def report(p, *what):
    global bad; bad += 1
    if bad < 60: print(os.path.basename(p), *what)
ERRORS = {-2146826281: '#DIV/0!', -2146826246: '#N/A', -2146826259: '#NAME?', -2146826288: '#NULL!', -2146826252: '#NUM!', -2146826265: '#REF!', -2146826273: '#VALUE!'}
def same_result(mine, v):
    if isinstance(v, bool): return mine == str(int(v))
    if isinstance(v, int) and v in ERRORS: return mine == ERRORS[v]
    if not isinstance(v, (int, float)): return mine.replace('\r\n', '\n') == str(v or '').replace('\r\n', '\n')
    try: return abs(float(mine) - v) <= abs(v) * 1e-14
    except ValueError: return False
def norm(f): return f.replace(' ', '').replace('\r\n', '\n').upper()
def ours(p):
    try: return json.load(open(p + '.json', encoding='utf-8'))
    except FileNotFoundError: return None
def excel(app, p):
    b = app.Workbooks.Open(p, 0, True)
    try:
        if 'epair' in app.Caption or '修复' in app.Caption or '修复' in b.Name: report(p, 'REPAIRED', app.Caption)
        app.CalculateFull()
        mine = ours(p)
        errors = 0
        for s in b.Worksheets:
            u = s.UsedRange
            top, left = u.Row, u.Column
            def grid(v): return v if isinstance(v, tuple) else ((v,),)
            formulas, values = grid(u.Formula2 if u.Count < 200000 else u.Formula), grid(u.Value2)
            seen = {}
            for r, row in enumerate(formulas):
                for c, f in enumerate(row):
                    if f in ('', None): continue
                    n, col = left + c, ''
                    while n: n, m = divmod(n - 1, 26); col = chr(65 + m) + col
                    seen[col + str(top + r)] = (f, values[r][c])
            if mine is None: continue
            for a, (f, v) in seen.items():
                got = mine.get(s.Name, {}).get(a)
                if got is None: 
                    if not (isinstance(f, str) and f.startswith('=')): report(p, s.Name, a, 'missing here', f)
                    continue
                if got[0]:
                    # 表格的本行引用,Excel 报告时省掉表名、写成 [@列]
                    short = lambda t: re.sub(r'(?:[^\W\d][\w.]*)?\[\[#THISROW\],\[([^\]]*)\]\]', r'[@\1]', norm(t)).replace('[@[', '[@').replace(']]', ']')
                    if short('=' + got[0]) != re.sub(r'@(?=[A-Z])', '', short(f)): report(p, s.Name, a, 'formula', got[0], '|', f)
                    if v == -2146826259: report(p, s.Name, a, '#NAME?', f)
                    # 我们写进去的结果(没有结果的是待重算),与 Excel 自己算的比
                    if got[1] and not re.search(r'TODAY|NOW|RAND', f) and not same_result(got[1], v): report(p, s.Name, a, 'result', got[1], v, f)
                elif isinstance(v, (int, float)) and not isinstance(v, bool):
                    if v < 0 and int(v) in range(-2146826300, -2146826200): continue
                    if got[1] == '' and s.Range(a).HasArray: continue # 数组公式铺开的旧结果,去掉了等 Excel 算
                    try: ok = abs(float(got[1]) - v) <= abs(v) * 1e-14
                    except ValueError: ok = got[1].startswith('#')
                    if not ok: report(p, s.Name, a, 'value', got[1], v)
                elif isinstance(v, bool): pass
                elif got[1].replace('\r\n', '\n') != str(v).replace('\r\n', '\n'): report(p, s.Name, a, 'text', repr(got[1]), repr(v))
        if mine is not None: threads(p, mine.get('', []), sheet_threads(b))
    finally: b.Close(False)
def sheet_threads(b):
    out = []
    for s in b.Worksheets:
        modern = set()
        for c in s.CommentsThreaded:
            said = [c] + [c.Replies(i + 1) for i in range(c.Replies.Count)]
            where = s.Name + '!' + c.Parent.Address.replace('$', '')
            modern.add(where)
            out.append((plain(where), bool(c.Resolved), [(m.Author.Name, plain(m.Text())) for m in said]))
        for c in s.Comments:
            where = s.Name + '!' + c.Parent.Address.replace('$', '').split(':')[0]
            if where not in modern: out.append((plain(where), False, [(c.Author, plain(c.Text()))]))
    return out
def plain(t): return re.sub(r'[\s\x00-\x1f]', '', t or '')
def word_thread(c):
    said = [c] + [c.Replies(i + 1) for i in range(c.Replies.Count)]
    return (plain(c.Scope.Text), bool(c.Done), [(m.Author, plain(m.Range.Text)) for m in said])
def threads(p, mine, real):
    # 批注按内容排好再比:哪一处、是否已解决、每条的作者和文字
    a = sorted((plain(c.get('quote', c['place'])), c['resolved'], [(m['author'], plain(m['text'])) for m in c['messages']]) for c in mine)
    b = sorted(real)
    if len(a) != len(b): report(p, 'comments', len(a), len(b), a, b); return
    for x, y in zip(a, b):
        if x[1:] != y[1:] or not (x[0] == y[0] or x[0].endswith('…') and y[0].startswith(x[0][:-1])): report(p, 'comment', x, y)
def word(app, p):
    d = app.Documents.Open(p, False, True, False)
    try:
        mine = ours(p)
        if mine is None: return
        # 公式在 Word 报告的文字里拆成一行一个符号,先整个去掉
        body = re.sub(r'(?:\r?(?:[\U0001d400-\U0001d7ff]|(?<=\r)[0-9+=]+(?=\r)))+\r?', '', d.Content.Text)
        real = [x for x in re.split('[\r\x07]', body)]
        def flat(t): return re.sub(r'[\U0001d400-\U0001d7ff][\U0001d400-\U0001d7ff0-9+=]*|\[\[[^\]]*\]\]|[\s\x00-\x1f\u200b/]', '', t)
        a = [t for t in (flat(x) for x in mine['paragraphs']) if t]; b = [t for t in (flat(x) for x in real) if t]
        if a != b:
            i = next((k for k, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
            report(p, 'text differs at', i, a[i:i+2], b[i:i+2])
        threads(p, mine.get('comments', []), [word_thread(c) for c in d.Comments if c.Ancestor is None])
    finally: d.Close(0)
app = w.DispatchEx('Word.Application' if kind == 'word' else 'Excel.Application')
app.Visible = False; app.DisplayAlerts = 0 if kind == 'word' else False
try:
    for p in paths:
        try: (word if kind == 'word' else excel)(app, p)
        except Exception as e: report(p, 'ERROR', str(e)[:200])
finally: app.Quit()
print(kind, len(paths), 'files,', bad, 'problems')
