# 用本机 Excel 生成公式比对样例。需要装有 Office 和 pywin32;平时不用跑,加了函数或规则时重新生成。
# 用法:office_formulas.py [输出文件,默认 tests/fixtures/documents/formulas.xlsx]
#
# office_formulas.txt 里「# 名字」是一张工作表,「A1:值」先填格子(单引号开头的当文字),其余每行一条公式。
# 公式从 Z1 往下放;前面写「?」的是我们不算、留给 Excel 的,AA 列记上「?」。
import os, re, sys, zipfile
import win32com.client

here = os.path.dirname(os.path.abspath(__file__))
target = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, '../fixtures/documents/formulas.xlsx'))


def fill(cell, text):
    if text.startswith('='):
        cell.Formula = text
    elif text.startswith("'"):
        cell.NumberFormat = '@'
        cell.Value2 = text[1:]
    elif text in ('TRUE', 'FALSE'):
        cell.Value2 = text == 'TRUE'
    elif text:
        try:
            cell.Value2 = float(text)
        except ValueError:
            cell.Value2 = text


def build(app, path):
    book = app.Workbooks.Add()
    book.RemovePersonalInformation = True
    sheets = {}
    name = None
    lines = [line.rstrip('\n') for line in open(os.path.join(here, 'office_formulas.txt'), encoding='utf-8') if line.strip()]
    for line in lines:
        if line.startswith('# '):
            name = line[2:]
            sheets[name] = book.Worksheets(1) if not sheets else book.Worksheets.Add(None, book.Worksheets(book.Worksheets.Count))
            sheets[name].Name = name
        elif found := re.match(r'^([A-Z]+\d+):(.*)$', line):
            fill(sheets[name].Range(found[1]), found[2])
    common = sheets['常见写法']
    for row, values in enumerate((('品名', '数量', '单价'), ('笔', 10, 2.5), ('纸', 4, 18), ('笔', 6, 3)), 1):
        common.Range(common.Cells(row, 9), common.Cells(row, 11)).Value2 = values
    table = common.ListObjects.Add(1, common.Range('I1:K4'), None, 1)
    table.Name = '明细'
    table.ShowTotals = True
    table.ListColumns(2).TotalsCalculation = 1
    book.Names.Add('数据区', '=常见写法!$C$2:$C$6')
    book.Names.Add('税率', '=0.06')
    rows = {}
    for line in lines:
        if line.startswith('# '):
            name = line[2:]
        elif line[0] in '=?':
            row = rows[name] = rows.get(name, 0) + 1
            cell = sheets[name].Cells(row, 26)
            cell.Formula = line.lstrip('?')
            if line[0] == '?':
                sheets[name].Cells(row, 27).Value2 = '?'
    app.CalculateFull()
    book.SaveAs(path, 51)
    book.Close(False)


def without_local_path(path):
    """Excel 把存盘时的文件夹写进 workbook.xml。"""
    with zipfile.ZipFile(path) as source:
        parts = [(item, source.read(item)) for item in source.namelist()]
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as out:
        for item, data in parts:
            if item == 'xl/workbook.xml':
                data = re.sub(rb'<mc:AlternateContent.*?</mc:AlternateContent>', b'', data, flags=re.S)
            out.writestr(zipfile.ZipInfo(item, (1980, 1, 1, 0, 0, 0)), data, zipfile.ZIP_DEFLATED)


app = win32com.client.DispatchEx('Excel.Application')
app.DisplayAlerts = False
try:
    if os.path.exists(target):
        os.remove(target)
    build(app, target.replace('/', '\\'))
finally:
    app.Quit()
without_local_path(target)
print(target, os.path.getsize(target), 'bytes')
