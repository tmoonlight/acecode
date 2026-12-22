# 需要本机装有 Excel 和 pywin32。把 DocumentsSheetViewSamples 写出来的预览内容与本机 Excel 报告的格式比对,每张表每种格式取一格。
# 用法:office_looks.py <工作簿目录> <预览内容目录> [起始 步长](可分几份并行)
import sys; sys.stdout.reconfigure(encoding='utf-8')
import collections, glob, json, os, time, pywintypes, win32com.client as w

books, views = map(os.path.abspath, sys.argv[1:3])
start, step = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (0, 1)
problems, compared = collections.Counter(), 0

def color(value): return '#%02X%02X%02X' % (int(value) & 255, int(value) >> 8 & 255, int(value) >> 16 & 255)
# Excel 按整数算深浅,差几级看不出来。
def near(a, b): return all(abs(int(a[i:i + 2], 16) - int(b[i:i + 2], 16)) <= 4 for i in (1, 3, 5))

def compare(book, view, name):
    global compared
    def report(place, what, ours, excel):
        problems[what] += 1
        if problems[what] <= 6: print(f'{name} {place} {what}: ours {ours!r}, Excel {excel!r}')
    for sheet in view['sheets']:
        if 'cells' not in sheet: continue
        ws, seen = book.Worksheets(sheet['name']), set()
        borders = {(cell[0], cell[1]): view['styles'][cell[2]].get('border', {}) for cell in sheet['cells']}
        for row, column, style, kind, value, *formula in sheet['cells']:
            if (style, kind) in seen: continue
            seen.add((style, kind))
            compared += 1
            cell, look, place = ws.Cells(row, column), view['styles'][style], f'{sheet["name"]}!R{row}C{column}'
            font, inside = cell.Font, cell.Interior
            for key, theirs in (('bold', font.Bold), ('italic', font.Italic), ('underline', font.Underline != -4142), ('strike', font.Strikethrough), ('wrap', cell.WrapText)):
                if theirs is not None and look.get(key, False) != bool(theirs): report(place, key, look.get(key, False), theirs)
            if font.Size and look.get('size', 11) != font.Size: report(place, 'size', look.get('size'), font.Size)
            if font.Color is not None and not near(look.get('color', '#000000'), color(font.Color)): report(place, 'color', look.get('color'), color(font.Color))
            solid = inside.Pattern == 1
            if solid and not near(look.get('fill', '#000000'), color(inside.Color)): report(place, 'fill', look.get('fill'), color(inside.Color))
            if inside.Pattern == -4142 and 'fill' in look: report(place, 'fill', look['fill'], None)
            align = {-4108: 'center', 7: 'center', -4131: 'left', -4152: 'right'}.get(cell.HorizontalAlignment)
            if look.get('align') != align: report(place, 'align', look.get('align'), cell.HorizontalAlignment)
            upright = {-4160: 'top', -4108: 'center'}.get(cell.VerticalAlignment)
            if look.get('vertical') != upright: report(place, 'vertical', look.get('vertical'), cell.VerticalAlignment)
            if not cell.MergeCells:
                for side, edge, down, across, other in (('left', 7, 0, -1, 'right'), ('top', 8, -1, 0, 'bottom'), ('bottom', 9, 1, 0, 'top'), ('right', 10, 0, 1, 'left')):
                    line, mine = cell.Borders(edge), look.get('border', {}).get(side)
                    # 相邻两格共用一条边:只查我们有而它没有的;隔壁也写了时 Excel 报的可能是隔壁那条,不比颜色。
                    if mine and line.LineStyle == -4142: report(place, 'border', mine, None)
                    if mine and other not in borders.get((row + down, column + across), {}) and line.Color is not None and not near(mine[1], color(line.Color)): report(place, 'border color', mine, color(line.Color))
            code = cell.NumberFormat
            if 'format' not in look and code not in ('General', 'G/通用格式'): report(place, 'format', None, code)
            theirs = cell.Value2
            if kind == 'n' and abs(theirs - value) > abs(value) * 1e-14 or kind in 'sb' and theirs != value and str(theirs).replace('\r\n', '\n') != value: report(place, 'value', value, theirs)
        for number, height, hidden in sheet['rows']:
            if bool(ws.Rows(number).Hidden) != hidden: report(f'{sheet["name"]} row {number}', 'hidden row', hidden, not hidden)
        for first, last, width, hidden in sheet['columns']:
            if bool(ws.Columns(first).Hidden) != (hidden or width == 0): report(f'{sheet["name"]} column {first}', 'hidden column', hidden, not hidden)

app = w.DispatchEx('Excel.Application')
app.DisplayAlerts = False
app.AutomationSecurity = 3
try:
    for path in sorted(glob.glob(os.path.join(books, '*.xls[xm]')))[start::step]:
        view = os.path.join(views, os.path.basename(path) + '.json')
        if not os.path.exists(view): continue
        for attempt in range(5):
            try:
                book = app.Workbooks.Open(path, 0, True)
                try: compare(book, json.load(open(view, encoding='utf-8')), os.path.basename(path))
                finally: book.Close(False)
                break
            except pywintypes.com_error: time.sleep(2) # Excel 正忙
        else: print(os.path.basename(path), 'NOT COMPARED')
finally: app.Quit()
print('cells compared', compared, 'problems', dict(problems))
