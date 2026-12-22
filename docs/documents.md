# Word 与 Excel

`.docx` / `.xlsx` / `.xlsm` 的读取、修改和批注。做法与[幻灯片](slides.md)相同:后台直接改 XML,没改过的部件连压缩数据都原样搬过去,不把文件读成自己的模型再整份重新生成。

## 分工

| 部分 | 位置 | 负责 |
| --- | --- | --- |
| 包读写 | [src/adapters/ooxml/](../src/adapters/ooxml) | zip 包、按原文位置改 XML、整份替换、新旧文字对齐;PPT 也用它 |
| 存盘 | [office_document.cpp](../src/adapters/tool/office_document.cpp) | 文件锁、版本比对、检查点、整份替换;各格式只提供自己的检查 |

## 包大小

上限:Windows x64 包因 Word / Excel 编辑增加的部分不超过 0.5 MB,`web/package.json` 不加依赖。

量法:同一套参数(`windows-x64-static`、MinSizeRel)打包,比 `acecode.exe` 与 `acecode-desktop.exe` 用 zlib 9 级压缩后的大小,以及 `web/dist` 里 js / css / html 用 gzip 9 级压缩后的总和。不与发布页上的安装包比,那里面还有别的变化。

| 时间点 | acecode.exe | acecode-desktop.exe | 两者合计 | 网页资源 |
| --- | --- | --- | --- | --- |
| 改动前(c69b709a) | 18,720,239 | 9,527,484 | 28,247,723 | 3,412,266 |
