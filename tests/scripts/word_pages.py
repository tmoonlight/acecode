"""记下真 Word 把一批 .docx 排成几页、每段在第几页,给 web/scripts/compare-word-pages.mjs 对照预览用。

    python tests/scripts/word_pages.py <放 .docx 的文件夹> <输出文件夹>

输出文件夹里是 word-pages.json 和每份文件的副本:副本的每一段开头加了编号书签(与后台给预览的相同)。
要装 Word、pywin32 和 lxml。原文件不改。

没写 pPrDefault 的文件(WPS 存的多半这样),新版 Word 会给每段加 8 磅段后距,WPS 不会;副本里补上空的,按没有间距算。
"""
import json
import pathlib
import re
import sys
import zipfile

import win32com.client
from lxml import etree

W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
MAX_PARAGRAPHS = 400
PAGE = 3  # wdActiveEndPageNumber
PAGES = 2  # wdStatisticPages


def tag(name):
    return f"{{{W}}}{name}"


def copy(source, target):
    with zipfile.ZipFile(source) as package:
        parts = {info.filename: package.read(info.filename) for info in package.infolist()}
    document = etree.fromstring(parts["word/document.xml"])
    for number, paragraph in enumerate(document.iter(tag("p")), 1):
        start, end = etree.Element(tag("bookmarkStart")), etree.Element(tag("bookmarkEnd"))
        for mark in (start, end):
            mark.set(tag("id"), str(9000000 + number))
        start.set(tag("name"), f"_ace_p{number}")
        at = 1 if len(paragraph) and paragraph[0].tag == tag("pPr") else 0
        paragraph.insert(at, start)
        paragraph.insert(at + 1, end)
    parts["word/document.xml"] = etree.tostring(document, xml_declaration=True, encoding="UTF-8", standalone=True)
    styles = parts.get("word/styles.xml", b"").decode("utf-8")
    if styles and "pPrDefault" not in styles:
        empty = "<w:pPrDefault><w:pPr/></w:pPrDefault></w:docDefaults>"
        if "</w:docDefaults>" in styles:
            styles = styles.replace("</w:docDefaults>", empty, 1)
        else:
            styles = re.sub(r"(<w:styles[^>]*>)", r"\1<w:docDefaults><w:rPrDefault><w:rPr/></w:rPrDefault>" + empty, styles, count=1)
        parts["word/styles.xml"] = styles.encode("utf-8")
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as package:
        for name, data in parts.items():
            package.writestr(name, data)


def main():
    source, target = map(pathlib.Path, sys.argv[1:3])
    target.mkdir(parents=True, exist_ok=True)
    result = {}
    word = win32com.client.DispatchEx("Word.Application")
    word.Visible, word.DisplayAlerts, word.AutomationSecurity = False, 0, 3
    try:
        for file in sorted(source.glob("*.docx")):
            if file.name.startswith("~$"):
                continue
            try:
                copy(file, target / file.name)
                document = word.Documents.Open(str((target / file.name).resolve()), False, True, False)
                document.Repaginate()
                rows = []
                for paragraph in document.Paragraphs:
                    if len(rows) >= MAX_PARAGRAPHS:
                        break
                    at = paragraph.Range.Start
                    rows.append([paragraph.Range.Text.strip("\r\x07\x0c")[:16], document.Range(at, at).Information(PAGE)])
                result[file.name] = {"pages": document.ComputeStatistics(PAGES), "rows": rows}
                document.Close(False)
            except Exception as error:  # 打不开的跳过,不影响别的
                print(f"跳过 {file.name}: {str(error)[:80]}")
    finally:
        word.Quit()
    (target / "word-pages.json").write_text(json.dumps(result, ensure_ascii=False), encoding="utf-8")
    print(f"{len(result)} 份")


if __name__ == "__main__":
    main()
