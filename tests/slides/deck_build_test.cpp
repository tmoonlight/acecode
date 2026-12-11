// 覆盖从零新建 PPT,以及表格、图表、图片、主题、版式、组合这些指令。文字和页面的基本指令在 deck_edit_test.cpp。
#include "slides/chart_parts.hpp"
#include "slides/deck_merge.hpp"
#include "slides/deck_template.hpp"
#include "slides/package_parts.hpp"
#include "test_support/slides_fixture.hpp"

#include <algorithm>

using namespace acecode::slides;
using namespace acecode_test::slides;

namespace {

int first_of(const PptxPackage& package, std::size_t number, const std::string& kind) {
    for (const auto& shape : slide(package, number).shapes) if (shape.kind == kind) return shape.id;
    return -1;
}

ShapeRect pixels(const PptxPackage& package, std::size_t number, int id) {
    const auto model = slide(package, number);
    const auto& rect = *model.find(id)->rect;
    return {rect.x / kEmuPerPixel, rect.y / kEmuPerPixel, rect.w / kEmuPerPixel, rect.h / kEmuPerPixel};
}

void expect_rect(const ShapeRect& rect, double x, double y, double w, double h) {
    EXPECT_NEAR(rect.x, x, 0.6);
    EXPECT_NEAR(rect.y, y, 0.6);
    EXPECT_NEAR(rect.w, w, 0.6);
    EXPECT_NEAR(rect.h, h, 0.6);
}

json sales() {
    return {{"categories", {"一季度", "二季度", "三季度"}},
            {"series", {{{"name", "华东"}, {"values", {12, 15.5, 18}}}, {{"name", "华南"}, {"values", {9, nullptr, 14}}}}}};
}

json with(json base, const json& more) {
    base.update(more);
    return base;
}

} // namespace

// 场景:六种外观各新建一份。期望:没有结构问题;同样的输入逐字节相同;每个版式都能用来加页并填上文字。
TEST(SlidesNewDeck, EveryThemeAndLayoutWorks) {
    for (const auto& theme : deck_themes()) {
        SCOPED_TRACE(theme.id);
        const auto bytes = new_deck(theme);
        EXPECT_EQ(bytes, new_deck(theme));
        const auto blank = PptxPackage::open(bytes);
        ASSERT_TRUE(blank);
        EXPECT_TRUE(package_problems(*blank).empty());
        json edits = json::array();
        edits.push_back({{"action", "set_text"}, {"slide", 1}, {"shape", 2}, {"text", "标题 " + theme.name}});
        for (const auto& layout : layouts(*blank)) edits.push_back({{"action", "add_slide"}, {"slide", 1}, {"layout", layout.name}});
        const auto edited = edit(bytes, edits);
        ASSERT_TRUE(edited.result.ok) << edited.result.error;
        EXPECT_EQ(layouts(*blank).size(), 9u); // 编辑器里排成三行三列
        EXPECT_EQ(edited.package->slides().size(), 10u);
        if (const char* folder = std::getenv("ACE_SLIDES_OUT")) {
            std::ofstream(std::filesystem::path(folder) / ("theme-" + theme.id + ".pptx"), std::ios::binary) << *edited.package->save();
        }
    }
}

// 场景:编辑器画版式示意图要各占位符的位置。新建的空白文件,以及 PowerPoint 存的样例(有的版式占位符没写位置)。
// 期望:新建的九个版式按母版顺序列出,封面有标题和副标题两块、空白一块也没有、日期页脚页码不算;
// PowerPoint 样例里每个版式的每一块都有正的大小(没写位置的取母版里同类的),标题类版式都有标题那一块。
TEST(SlidesNewDeck, DescribesWhereEachLayoutPutsItsPlaceholders) {
    const auto made = layout_previews(*PptxPackage::open(new_deck(*find_deck_theme("plain"))));
    ASSERT_EQ(made.size(), 9u);
    EXPECT_EQ(made.front().name, "标题幻灯片");
    std::vector<std::string> cover;
    for (const auto& box : made.front().boxes) cover.push_back(box.type);
    EXPECT_EQ(cover, (std::vector<std::string>{"ctrTitle", "subTitle"}));
    EXPECT_EQ(made.back().name, "空白");
    EXPECT_TRUE(made.back().boxes.empty());
    const auto sample = layout_previews(*PptxPackage::open(fixture()));
    ASSERT_GT(sample.size(), 5u);
    for (const auto& layout : sample) {
        SCOPED_TRACE(layout.name);
        for (const auto& box : layout.boxes) EXPECT_TRUE(box.rect.w > 0 && box.rect.h > 0) << box.type;
        if (layout.name == "标题和内容" || layout.name == "仅标题") {
            EXPECT_TRUE(std::any_of(layout.boxes.begin(), layout.boxes.end(), [](const LayoutBox& box) { return box.type == "title"; }));
        }
    }
}

// 场景:模型照大纲从零写一份:封面、要点、两栏、三个重点、表格、图表、结尾。
// 期望:文字都进了对应的占位符;装得下的不报提醒。
TEST(SlidesNewDeck, BuildsAWholeDeckFromAnOutline) {
    const auto edited = edit(new_deck(*find_deck_theme("business")), {
        {{"action", "set_text"}, {"slide", 1}, {"shape", 2}, {"text", "2027 年增长计划"}},
        {{"action", "set_text"}, {"slide", 1}, {"shape", 3}, {"text", "产品与市场部"}},
        {{"action", "add_slide"}, {"slide", 1}, {"layout", "标题和内容"}, {"texts", {"三个判断", "老客户续费是基本盘\n\t续费率目标 90%\n新行业从制造业切入\n交付要再快一周"}}},
        {{"action", "add_slide"}, {"slide", 2}, {"layout", "两栏内容"}, {"texts", {"做什么,不做什么", "聚焦三个行业\n统一报价", "不接定制项目\n不做低价竞争"}}},
        {{"action", "add_slide"}, {"slide", 3}, {"layout", "三个重点"}, {"texts", {"目标", "90%", "续费率", "+35%", "新签合同额", "45 天", "平均交付周期"}}},
        {{"action", "add_slide"}, {"slide", 4}, {"layout", "仅标题"}, {"texts", {"分区目标"}}},
        {{"action", "add_table"}, {"slide", 5}, {"x", 80}, {"y", 170}, {"width", 1120}, {"rows", {{"区域", "目标", "负责人"}, {"华东", 1200, "张"}, {"华南", 900, "李"}}}},
        {{"action", "add_slide"}, {"slide", 5}, {"layout", "仅标题"}, {"texts", {"季度走势"}}},
        with({{"action", "add_chart"}, {"slide", 6}, {"chart", "column"}, {"x", 80}, {"y", 160}, {"width", 1120}, {"height", 470}}, sales()),
        {{"action", "add_slide"}, {"slide", 6}, {"layout", "节标题"}, {"texts", {"把交付做快,比把功能做多更值钱。", "客户访谈"}}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_TRUE(edited.result.warnings.empty()) << edited.result.warnings.front();
    const auto text = describe_deck(*edited.package, {}, 1 << 20);
    EXPECT_NE(text.find("7 slides"), std::string::npos);
    EXPECT_NE(text.find("    | \t续费率目标 90%"), std::string::npos) << text;
    EXPECT_NE(text.find("| row 2: 华东 | 1200 | 张"), std::string::npos);
    EXPECT_NE(text.find("| series 华东: 12 | 15.5 | 18"), std::string::npos);
}

// 场景:往一个小文本框里塞一大段字。期望:照样保存,但提醒大概需要多高;换成短的就不提醒。
TEST(SlidesNewDeck, WarnsWhenTextProbablyOverflows) {
    std::string longer;
    for (int i = 0; i < 30; ++i) longer += "这是一段很长的说明文字。";
    const auto edited = edit(new_deck(*find_deck_theme("plain")), {
        {{"action", "add_shape"}, {"slide", 1}, {"x", 40}, {"y", 40}, {"width", 200}, {"height", 60}, {"text", longer}},
        {{"action", "add_shape"}, {"slide", 1}, {"x", 40}, {"y", 400}, {"width", 400}, {"height", 60}, {"text", "短"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    ASSERT_EQ(edited.result.warnings.size(), 1u);
    EXPECT_EQ(edited.result.warnings.front().rfind("slide 1 shape 4 ", 0), 0u) << edited.result.warnings.front();
}

// 场景:真实模型在 52 px 的圆里写「01」(15 磅)、96 px 的圆里写「星图」(24 磅);同样的字放进同样大的矩形。
// 期望:圆里的两处提醒,说明是形状里的文字区域放不下;矩形里的不提醒。
// 回归:以前按外框估算,圆里的字在 PowerPoint 里折成两行却没有提醒(圆里的文字只排在内接的那一块)。
TEST(SlidesNewDeck, WarnsWhenTextDoesNotFitInsideAnEllipse) {
    const auto edited = edit(new_deck(*find_deck_theme("plain")), {
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "ellipse"}, {"x", 100}, {"y", 264}, {"width", 52}, {"height", 52}, {"text", "01"}, {"size", 15}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "ellipse"}, {"x", 300}, {"y", 300}, {"width", 96}, {"height", 96}, {"text", "星图"}, {"size", 24}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "rect"}, {"x", 500}, {"y", 264}, {"width", 52}, {"height", 52}, {"text", "01"}, {"size", 15}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "rect"}, {"x", 700}, {"y", 300}, {"width", 96}, {"height", 96}, {"text", "星图"}, {"size", 24}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    ASSERT_EQ(edited.result.warnings.size(), 2u) << edited.result.warnings.size();
    const int first = slide(*edited.package, 1).shapes[slide(*edited.package, 1).shapes.size() - 4].id;
    for (int i = 0; i < 2; ++i) {
        const auto& warning = edited.result.warnings[static_cast<std::size_t>(i)];
        EXPECT_EQ(warning.rfind("slide 1 shape " + std::to_string(first + i) + " ", 0), 0u) << warning;
        EXPECT_NE(warning.find("text area inside this shape"), std::string::npos) << warning;
    }
}

// 场景:表格加行、加列、删行、删列。期望:新格子带上给的文字,总宽不变,表高跟着行数变;最后一行不能删。
TEST(SlidesTables, AddsAndDeletesRowsAndColumns) {
    const auto source = fixture();
    const int table = first_of(*PptxPackage::open(source), 5, "table");
    const auto before = pixels(*PptxPackage::open(source), 5, table);
    const json at{{"slide", 5}, {"shape", table}};
    const auto edited = edit(source, {
        with(at, {{"action", "add_table_row"}, {"row", 2}, {"texts", {"安徽", 520, "80%", "+5%"}}}),
        with(at, {{"action", "add_table_column"}, {"column", 1}, {"texts", {"负责人", "甲", "乙"}}}),
        with(at, {{"action", "delete_table_column"}, {"column", 5}}),
        with(at, {{"action", "delete_table_row"}, {"row", 5}})});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto text = describe_slide(*edited.package, 4);
    EXPECT_NE(text.find("| row 1: 区域 | 负责人 | 新签(万) | 续费率\n"), std::string::npos) << text;
    EXPECT_NE(text.find("| row 3: 安徽 | 乙 | 520 | 80%\n"), std::string::npos) << text;
    EXPECT_EQ(text.find("row 5"), std::string::npos);
    const auto after = pixels(*edited.package, 5, table);
    expect_rect(after, before.x, before.y, before.w, before.h);
    json all = json::array();
    for (int i = 0; i < 4; ++i) all.push_back(with(at, {{"action", "delete_table_row"}, {"row", 1}}));
    EXPECT_NE(edit(source, all).result.error.find("edit 4: the last row"), std::string::npos);
}

// 场景:六种图表各插一个。期望:缓存和内嵌工作簿里的数字一致;空缺的点两边都空着;饼图只许一个系列。
TEST(SlidesCharts, AddsEveryKindWithMatchingWorkbook) {
    json edits = json::array();
    int row = 0;
    for (const auto* kind : {"column", "bar", "line", "area"}) {
        edits.push_back(with({{"action", "add_chart"}, {"slide", 1}, {"chart", kind}, {"x", 20 + row % 2 * 630}, {"y", 20 + row / 2 * 350},
                              {"width", 600}, {"height", 320}, {"title", kind}, {"stacked", row == 3}}, sales()));
        ++row;
    }
    edits.push_back({{"action", "add_slide"}, {"slide", 1}, {"layout", "空白"}});
    for (const auto* kind : {"pie", "doughnut"}) {
        edits.push_back({{"action", "add_chart"}, {"slide", 2}, {"chart", kind}, {"x", row % 2 * 630 + 20}, {"y", 100}, {"width", 600}, {"height", 500},
                         {"categories", {"甲", "乙", "丙"}}, {"series", {{{"name", "占比"}, {"values", {50, 30, 20}}}}}});
        ++row;
    }
    const auto edited = edit(new_deck(*find_deck_theme("plain")), edits);
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    int charts = 0;
    for (const auto& part : edited.package->parts()) {
        if (part.rfind("ppt/charts/chart", 0) != 0) continue;
        ++charts;
        std::string error;
        const auto data = read_chart_data(*edited.package->read(part), error);
        ASSERT_TRUE(data) << error;
        const auto workbook = related_part(*edited.package, part, "/package");
        ASSERT_FALSE(workbook.empty());
        EXPECT_EQ(*edited.package->read(workbook), chart_workbook(*data));
    }
    EXPECT_EQ(charts, 6);
    auto two = with({{"action", "add_chart"}, {"slide", 1}, {"chart", "pie"}, {"x", 0}, {"y", 0}, {"width", 10}, {"height", 10}}, sales());
    EXPECT_NE(edit(json::array({two})).result.error.find("one series"), std::string::npos);
}

// 场景:给 PowerPoint 做的图表换数据:系列从三个变两个再变四个,分类从四个变三个。
// 期望:名字、分类、数值都换了;新系列有自己的编号和颜色;其它样式不动;有公式的工作簿拒绝整份替换。
TEST(SlidesCharts, ChangesTheDataOfAnExistingChart) {
    const auto source = fixture();
    const auto before = PptxPackage::open(source);
    const int chart = first_of(*before, 6, "chart");
    const auto part = related_part(*before, before->slides()[5], "/chart");
    std::string error;
    ASSERT_EQ(read_chart_data(*before->read(part), error)->series.size(), 3u);
    const auto fewer = edit(source, json::array({with({{"action", "set_chart_data"}, {"slide", 6}, {"shape", chart}}, sales())}));
    ASSERT_TRUE(fewer.result.ok) << fewer.result.error;
    auto data = read_chart_data(*fewer.package->read(part), error);
    ASSERT_EQ(data->series.size(), 2u);
    EXPECT_EQ(data->categories, (std::vector<std::string>{"一季度", "二季度", "三季度"}));
    EXPECT_EQ(data->series[1].name, "华南");
    EXPECT_FALSE(data->series[1].values[1]);

    json four = {{"categories", {"a", "b"}}, {"series", json::array()}};
    for (int i = 0; i < 4; ++i) four["series"].push_back({{"name", "S" + std::to_string(i)}, {"values", {i, i + 1}}});
    const auto more = edit(source, json::array({with({{"action", "set_chart_data"}, {"slide", 6}, {"shape", chart}}, four)}));
    ASSERT_TRUE(more.result.ok) << more.result.error;
    data = read_chart_data(*more.package->read(part), error);
    ASSERT_EQ(data->series.size(), 4u);
    const auto xml = *more.package->read(part);
    EXPECT_NE(xml.find("<c:order val=\"3\"/>"), std::string::npos);
    EXPECT_NE(xml.find("accent4"), std::string::npos);

    auto guarded = PptxPackage::open(source);
    const auto workbook = related_part(*guarded, part, "/package");
    auto book = PptxPackage::open_archive(*guarded->read(workbook));
    for (const auto& name : book->parts()) {
        if (name != "xl/worksheets/sheet1.xml") continue;
        auto sheet = *book->read(name);
        sheet.insert(sheet.find("<v>"), "<f>1+1</f>");
        book->write(name, sheet);
    }
    guarded->write(workbook, *book->save());
    const auto refused = edit(*guarded->save(), json::array({with({{"action", "set_chart_data"}, {"slide", 6}, {"shape", chart}}, sales())}));
    EXPECT_NE(refused.result.error.find("formulas or several sheets"), std::string::npos) << refused.result.error;
}

// 场景:旋转、翻转,再移动组合里的一个成员。期望:旋转角写进文件;成员到了指定位置,组合的边框重新贴合,别的成员不动。
TEST(SlidesShapes, RotatesAndMovesInsideGroups) {
    const auto source = fixture();
    const auto before = slide(*PptxPackage::open(source), 4);
    const auto group = std::find_if(before.shapes.begin(), before.shapes.end(), [](const ShapeInfo& s) { return s.kind == "group"; });
    ASSERT_NE(group, before.shapes.end());
    const auto& moved = *(group + 1);
    const auto& other = *(group + 2);
    ASSERT_EQ(other.parent, moved.parent);
    const auto still = pixels(*PptxPackage::open(source), 4, other.id);
    const int plain = std::find_if(before.shapes.begin(), before.shapes.end(), [](const ShapeInfo& s) { return s.depth == 0 && s.kind == "shape"; })->id;
    const auto edited = edit(source, {
        {{"action", "set_position"}, {"slide", 4}, {"shape", moved.id}, {"x", 700}, {"y", 500}, {"width", 120}, {"height", 80}},
        {{"action", "set_position"}, {"slide", 4}, {"shape", plain}, {"rotation", -30}, {"flip_horizontal", true}},
        {{"action", "set_position"}, {"slide", 1}, {"shape", 2}, {"rotation", 10}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    expect_rect(pixels(*edited.package, 4, moved.id), 700, 500, 120, 80);
    expect_rect(pixels(*edited.package, 4, other.id), still.x, still.y, still.w, still.h);
    const auto box = pixels(*edited.package, 4, group->id);
    EXPECT_NEAR(box.x + box.w, std::max(820.0, still.x + still.w), 1);
    EXPECT_NEAR(slide(*edited.package, 4).find(plain)->rotation, 330, 0.01);
    EXPECT_TRUE(slide(*edited.package, 4).find(plain)->flipped);
    EXPECT_NEAR(slide(*edited.package, 1).find(2)->rotation, 10, 0.01);
    const int chart = first_of(*PptxPackage::open(source), 6, "chart");
    EXPECT_NE(edit({{{"action", "set_position"}, {"slide", 6}, {"shape", chart}, {"rotation", 5}}}).result.error.find("cannot be rotated"), std::string::npos);
}

// 场景:模型画往右上、往左下的斜线时自然写负的高度或宽度;新形状同时给了旋转角度。
// 期望:线从 (x, y) 画到 (x + width, y + height),框是正的、用翻转标记方向(PowerPoint 的写法);旋转角写进新形状。
// 回归:以前负数直接报错,模型改成「转 180 度」重试,斜线方向就反了;新形状的 rotation 被悄悄忽略。
TEST(SlidesShapes, DrawsLinesTowardAnyDirectionAndRotatesNewShapes) {
    const auto edited = edit(new_deck(*find_deck_theme("plain")), {
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "line"}, {"x", 840}, {"y", 450}, {"width", 74}, {"height", -112}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "line"}, {"x", 988}, {"y", 154}, {"width", -44}, {"height", 118}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "line"}, {"x", 100}, {"y", 100}, {"width", 300}, {"height", 0}},
        {{"action", "add_shape"}, {"slide", 1}, {"geometry", "rect"}, {"x", 100}, {"y", 300}, {"width", 200}, {"height", 100}, {"rotation", 30}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto model = slide(*edited.package, 1);
    const int first = model.shapes[model.shapes.size() - 4].id;
    expect_rect(pixels(*edited.package, 1, first), 840, 338, 74, 112);
    expect_rect(pixels(*edited.package, 1, first + 1), 944, 154, 44, 118);
    expect_rect(pixels(*edited.package, 1, first + 2), 100, 100, 300, 0);
    const auto xml = *edited.package->read(edited.package->slides()[0]);
    EXPECT_NE(xml.find("<a:xfrm flipV=\"1\">"), std::string::npos) << xml;
    EXPECT_NE(xml.find("<a:xfrm flipH=\"1\">"), std::string::npos) << xml;
    EXPECT_NEAR(model.find(first + 3)->rotation, 30, 0.01);
    EXPECT_FALSE(model.find(first + 2)->flipped);
    const auto empty = edit(new_deck(*find_deck_theme("plain")),
        {{{"action", "add_shape"}, {"slide", 1}, {"geometry", "line"}, {"x", 1}, {"y", 1}, {"width", 0}, {"height", 0}}});
    EXPECT_NE(empty.result.error.find("needs a width or a height"), std::string::npos) << empty.result.error;
}

// 场景:同一页复制形状,把图表、SmartArt、图片形状复制到别的页。
// 期望:编号不重复;图表和 SmartArt 各有自己的一份,改副本不影响原件;占位符副本有自己的位置。
TEST(SlidesShapes, CopiesWithinAndAcrossSlides) {
    const auto source = fixture();
    const auto before = PptxPackage::open(source);
    const int chart = first_of(*before, 6, "chart");
    const int art = first_of(*before, 3, "smartart");
    const auto edited = edit(source, {
        {{"action", "copy_shape"}, {"slide", 1}, {"shapes", {2, 3}}},
        {{"action", "copy_shape"}, {"slide", 6}, {"shape", chart}, {"to", 2}},
        {{"action", "copy_shape"}, {"slide", 6}, {"shape", chart}},
        {{"action", "copy_shape"}, {"slide", 3}, {"shape", art}, {"to", 1}},
        with({{"action", "set_chart_data"}, {"slide", 2}, {"shape", 4}}, sales())});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    EXPECT_EQ(edited.result.done.front(), "slide 1: copied as shape 4, 5");
    const auto first = slide(*edited.package, 1);
    EXPECT_EQ(first.shapes.size(), 5u);
    const auto original = pixels(*edited.package, 1, 2);
    expect_rect(pixels(*edited.package, 1, 4), original.x + 20, original.y + 20, original.w, original.h);
    std::set<std::string> charts;
    for (const auto& part : edited.package->parts()) if (part.rfind("ppt/charts/chart", 0) == 0) charts.insert(part);
    EXPECT_EQ(charts.size(), 3u);
    EXPECT_NE(describe_slide(*edited.package, 5).find(describe_slide(*before, 5).substr(describe_slide(*before, 5).find("| series"), 30)), std::string::npos);
    EXPECT_NE(describe_slide(*edited.package, 0).find("| 步骤 5"), std::string::npos);
}

// 场景:从一份 PPT 复制图表、SmartArt、带跳页链接的形状和图片,贴到新建的另一份;同一份里剪掉之后再贴回来。
// 期望:用到的部件都跟着过来并登记了类型;跳到原文件某页的链接去掉;图片同内容不重复存;原文件没被改。
TEST(SlidesShapes, PastesFromAnotherDeck) {
    auto made = edit(fixture(), {{{"action", "add_picture"}, {"slide", 1}, {"image", "logo.png"}, {"x", 10}, {"y", 10}, {"width", 50}}});
    ASSERT_TRUE(made.result.ok) << made.result.error;
    const int picture = made.result.created.front();
    const auto& origin = *made.package;
    const auto blank = new_deck(*find_deck_theme("plain"));
    const auto paste = [](int from, int shape) { return json{{"action", "copy_shape"}, {"slide", from}, {"shapes", json::array({shape})}, {"to", 1}}; };
    json edits = json::array({paste(6, first_of(origin, 6, "chart")), paste(3, first_of(origin, 3, "smartart")), paste(1, picture), paste(1, picture)});
    const auto linked = slide(origin, 4);
    for (const auto& shape : linked.shapes) if (shape.depth == 0) edits.push_back(paste(4, shape.id));
    const auto pasted = edit(blank, edits, &origin);
    ASSERT_TRUE(pasted.result.ok) << pasted.result.error;
    const auto& package = *pasted.package;
    EXPECT_NE(describe_slide(package, 0).find("| 步骤 5"), std::string::npos);
    EXPECT_NE(describe_slide(package, 0).find("| series"), std::string::npos);
    int images = 0;
    for (const auto& part : package.parts()) images += part.rfind("ppt/media/", 0) == 0;
    int original_images = 0;
    for (const auto& part : origin.parts()) original_images += part.rfind("ppt/media/", 0) == 0;
    EXPECT_LE(images, original_images);
    EXPECT_EQ(package.read(package.slides().front())->find("hlinksldjump"), std::string::npos);
    EXPECT_EQ(package.slides().size(), 1u);

    if (const char* folder = std::getenv("ACE_SLIDES_OUT")) std::ofstream(std::filesystem::path(folder) / "pasted.pptx", std::ios::binary) << *package.save();

    // 剪掉再贴:文件里已经没有它了,从剪之前的内容里取。
    const auto whole = origin.save();
    ASSERT_TRUE(whole);
    const auto cut = edit(*whole, {{{"action", "delete_shape"}, {"slide", 1}, {"shape", picture}}});
    ASSERT_TRUE(cut.result.ok) << cut.result.error;
    const auto back = edit(*cut.package->save(), json::array({paste(1, picture)}), &origin);
    ASSERT_TRUE(back.result.ok) << back.result.error;
    expect_rect(pixels(*back.package, 1, back.result.created.front()), 10, 10, 50, 25);
}

// 场景:三个形状组合,再拆开。期望:组合后位置不变、边框贴合;拆开后回到原来的位置;占位符和表格不能组合。
TEST(SlidesShapes, GroupsAndUngroups) {
    json edits = json::array();
    for (int i = 0; i < 3; ++i) {
        edits.push_back({{"action", "add_shape"}, {"slide", 1}, {"geometry", "ellipse"}, {"x", 100 + i * 200}, {"y", 60 + i * 30}, {"width", 100}, {"height", 100}});
    }
    edits.push_back({{"action", "group"}, {"slide", 1}, {"shapes", {4, 5, 6}}});
    const auto grouped = edit(new_deck(*find_deck_theme("plain")), edits);
    ASSERT_TRUE(grouped.result.ok) << grouped.result.error;
    EXPECT_EQ(grouped.result.done.back(), "slide 1: grouped as shape 7");
    expect_rect(pixels(*grouped.package, 1, 7), 100, 60, 500, 160);
    expect_rect(pixels(*grouped.package, 1, 5), 300, 90, 100, 100);
    const auto apart = edit(*grouped.package->save(), {
        {{"action", "set_position"}, {"slide", 1}, {"shape", 7}, {"x", 200}, {"width", 1000}},
        {{"action", "ungroup"}, {"slide", 1}, {"shape", 7}}});
    ASSERT_TRUE(apart.result.ok) << apart.result.error;
    EXPECT_FALSE(slide(*apart.package, 1).find(7));
    expect_rect(pixels(*apart.package, 1, 5), 600, 90, 200, 100);
    EXPECT_NE(edit({{{"action", "group"}, {"slide", 1}, {"shapes", {2, 3}}}}).result.error.find("placeholder"), std::string::npos);
}

// 场景:裁掉图片左边四分之一和上面一半;把图片放进图片占位符;替换图片。
// 期望:留下的部分在页面上不动;占位符变成图片、位置大小不变、多余的边裁掉;旧图片不留在包里。
TEST(SlidesPictures, CropsFillsPlaceholdersAndReplaces) {
    const auto source = new_deck(*find_deck_theme("plain"));
    const auto edited = edit(source, {
        {{"action", "add_picture"}, {"slide", 1}, {"image", "logo.png"}, {"x", 100}, {"y", 100}, {"width", 400}},
        {{"action", "crop_picture"}, {"slide", 1}, {"shape", 4}, {"crop_left", 25}, {"crop_top", 50}},
        {{"action", "add_slide"}, {"slide", 1}, {"layout", "图片和文字"}, {"texts", {"标题", "说明"}}},
        {{"action", "add_picture"}, {"slide", 2}, {"shape", 3}, {"image", "logo.png"}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    expect_rect(pixels(*edited.package, 1, 4), 200, 200, 300, 100);
    EXPECT_NE(edited.package->read(edited.package->slides()[0])->find("<a:srcRect l=\"25000\" t=\"50000\"/>"), std::string::npos);
    const auto second = slide(*edited.package, 2);
    EXPECT_EQ(second.find(3)->kind, "picture");
    EXPECT_EQ(second.find(3)->placeholder, "pic");
    expect_rect(pixels(*edited.package, 2, 3), 0, 0, 620, 720);
    const auto replaced = edit(*edited.package->save(), {{{"action", "add_picture"}, {"slide", 1}, {"shape", 4}, {"image", "logo.png"}}});
    ASSERT_TRUE(replaced.result.ok) << replaced.result.error;
    int pictures = 0;
    for (const auto& part : replaced.package->parts()) pictures += part.rfind("ppt/media/", 0) == 0;
    EXPECT_EQ(pictures, 2);
}

// 场景:给 PowerPoint 做的文件换主题、换背景;再换一页的版式。
// 期望:配色和字体换成新的,深色外观连文字和背景一起反过来;换版式后文字都还在,空的占位符补齐。
TEST(SlidesDesign, ChangesThemeBackgroundAndLayout) {
    const auto source = fixture();
    const auto before = PptxPackage::open(source);
    std::string two;
    for (const auto& layout : layouts(*before)) if (layout.name == "两栏内容") two = layout.name;
    ASSERT_FALSE(two.empty());
    const auto edited = edit(source, {
        {{"action", "set_theme"}, {"theme", "dark"}},
        {{"action", "set_background"}, {"slide", 1}, {"fill", "#203040"}},
        {{"action", "set_layout"}, {"slide", 2}, {"layout", two}}});
    ASSERT_TRUE(edited.result.ok) << edited.result.error;
    const auto& now = *edited.package;
    const auto master = related_part(now, related_part(now, now.slides()[0], "/slideLayout"), "/slideMaster");
    EXPECT_NE(now.read(related_part(now, master, "/theme"))->find("38BDF8"), std::string::npos);
    EXPECT_NE(now.read(master)->find("bg1=\"dk1\""), std::string::npos);
    EXPECT_NE(now.read(now.slides()[0])->find("<a:srgbClr val=\"203040\"/>"), std::string::npos);
    const auto text = describe_slide(now, 1);
    EXPECT_NE(text.find("layout \"两栏内容\""), std::string::npos) << text;
    EXPECT_NE(text.find("瓶颈从实施"), std::string::npos);
    EXPECT_EQ(slide(now, 2).shapes.size(), 3u);
    const auto undone = edit(*now.save(), {{{"action", "set_background"}, {"slide", 1}, {"fill", "none"}}, {{"action", "set_theme"}, {"font", "黑体"}}});
    ASSERT_TRUE(undone.result.ok) << undone.result.error;
    EXPECT_EQ(undone.package->read(undone.package->slides()[0])->find("<p:bg"), std::string::npos);
    EXPECT_NE(undone.package->read(related_part(now, master, "/theme"))->find("typeface=\"黑体\""), std::string::npos);
    EXPECT_NE(undone.package->read(related_part(now, master, "/theme"))->find("38BDF8"), std::string::npos);
}

// 场景:逐个删掉组合里的成员。期望:组合的边框跟着缩小;最后一个删掉后组合也没了。
TEST(SlidesShapes, DeletesMembersOfAGroup) {
    json edits = json::array();
    for (int i = 0; i < 2; ++i) edits.push_back({{"action", "add_shape"}, {"slide", 1}, {"geometry", "rect"}, {"x", 100 + i * 300}, {"y", 50}, {"width", 100}, {"height", 100}});
    edits.push_back({{"action", "group"}, {"slide", 1}, {"shapes", {4, 5}}});
    edits.push_back({{"action", "delete_shape"}, {"slide", 1}, {"shape", 5}});
    const auto one = edit(new_deck(*find_deck_theme("plain")), edits);
    ASSERT_TRUE(one.result.ok) << one.result.error;
    expect_rect(pixels(*one.package, 1, 6), 100, 50, 100, 100);
    const auto none = edit(*one.package->save(), {{{"action", "delete_shape"}, {"slide", 1}, {"shape", 4}}});
    ASSERT_TRUE(none.result.ok) << none.result.error;
    EXPECT_FALSE(slide(*none.package, 1).find(6));
}

// 场景:用户在编辑器里改第 2 页的标题,同时 AI 改了第 2 页的正文、加了一页、改了第 5 页。
// 期望:自动合并,两边的修改都在,文件没有新问题;两边改了同一个对象时合不了。
// 两边在同一页各加一个对象会分到同一个编号,也要都留下、编号不重复。
TEST(SlidesMerge, KeepsBothSidesUnlessTheyTouchTheSameObject) {
    const auto base = fixture();
    const int table = first_of(*PptxPackage::open(base), 5, "table");
    const auto mine = edit(base, {{{"action", "set_text"}, {"slide", 2}, {"shape", 2}, {"text", "我改的标题"}},
                                  {{"action", "add_shape"}, {"slide", 1}, {"x", 10}, {"y", 10}, {"width", 100}, {"height", 40}, {"text", "我加的"}}});
    const auto theirs = edit(base, {{{"action", "set_text"}, {"slide", 2}, {"shape", 3}, {"text", "AI 写的正文"}},
                                    {{"action", "set_text"}, {"slide", 5}, {"shape", table}, {"row", 2}, {"column", 1}, {"text", "AI 改的格子"}},
                                    {{"action", "duplicate_slide"}, {"slide", 6}},
                                    {{"action", "add_shape"}, {"slide", 1}, {"x", 10}, {"y", 90}, {"width", 100}, {"height", 40}, {"text", "AI 加的"}}});
    ASSERT_EQ(mine.result.created, theirs.result.created);
    const auto merged = merge_decks(base, *mine.package->save(), *theirs.package->save());
    ASSERT_TRUE(merged);
    const auto package = PptxPackage::open(*merged);
    EXPECT_TRUE(package_problems(*package).empty());
    EXPECT_EQ(package->slides().size(), 7u);
    const auto text = describe_deck(*package, {}, 1 << 20);
    for (const auto* expected : {"我改的标题", "我加的", "AI 加的", "AI 写的正文", "AI 改的格子"}) EXPECT_NE(text.find(expected), std::string::npos) << expected;
    std::set<int> ids;
    const auto first = slide(*package, 1);
    for (const auto& shape : first.shapes) EXPECT_TRUE(ids.insert(shape.id).second) << shape.id;
    if (const char* folder = std::getenv("ACE_SLIDES_OUT")) std::ofstream(std::filesystem::path(folder) / "merged.pptx", std::ios::binary) << *merged;

    const auto clash = edit(base, {{{"action", "set_text"}, {"slide", 2}, {"shape", 2}, {"text", "AI 也改标题"}}});
    EXPECT_FALSE(merge_decks(base, *mine.package->save(), *clash.package->save()));
    const auto same = edit(base, {{{"action", "set_text"}, {"slide", 2}, {"shape", 2}, {"text", "我改的标题"}}});
    EXPECT_TRUE(merge_decks(base, *mine.package->save(), *same.package->save()));
}
