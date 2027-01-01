#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 没有界面的电脑用 acecode daemon pair / phones 配对和管理手机:二维码、多个后台谁接手机、终端里的整个流程。
// 授权库是真的,放在临时数据目录里;中继那一头由 Answering 扮演,不联网。
#include "daemon/mobile/phone_lease.hpp"
#include "daemon/mobile/phones_cli.hpp"
#include "daemon/mobile/qr_code.hpp"
#include "daemon/mobile/terminal_account.hpp"
#include "test_support/memory/memory_test_home.hpp"
#include "utils/joining_thread.hpp"
#include "workspace/workspace_registry.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_mobile/ticket.hpp>
#include <gtest/gtest.h>
#include <atomic>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace acecode::daemon {
namespace {
using namespace ace::mobile;
using namespace std::chrono_literals;

// 场景:一张标准配对短码。
// 期望:与网页端 qrcode-generator、OpenCV 都核对过的图案逐格一致;改坏任何一步这里先红。
TEST(MobileQrCode, DrawsThePairingCode) {
    const std::vector<std::string> expected = {
        "#######.#.....#######", "#.....#..#....#.....#", "#.###.#...###.#.###.#", "#.###.#.###.#.#.###.#",
        "#.###.#.###.#.#.###.#", "#.....#.#...#.#.....#", "#######.#.#.#.#######", "........#####........",
        "#...#.####...#####..#", ".###.....##.###.####.", "...#.##.####..####.##", ".####..#..#...#.#.#..",
        "..#.###...####..##...", "........#..##.###.#.#", "#######.#..###.#.#...", "#.....#..#.#######..#",
        "#.###.#.#...###.#.##.", "#.###.#..##...#.#.###", "#.###.#..#.##....#...", "#.....#..#######....#",
        "#######.#..###....###"};
    const QrCode code("ACE20123456789ABCDEF");
    ASSERT_EQ(code.size(), 21);
    for (int y = 0; y < 21; ++y) {
        std::string row;
        for (int x = 0; x < 21; ++x) row += code.dark(x, y) ? '#' : '.';
        EXPECT_EQ(row, expected[static_cast<size_t>(y)]) << y;
    }
    EXPECT_FALSE(code.dark(-1, 0) || code.dark(0, 21));
}

// 场景:更长的内容(自建中继的短码、没有中继时的整段 JSON),以及装不下的内容。
// 期望:大小写字母都能装,图案随长度变大;装不下时报错,不画一张扫不出来的图。
TEST(MobileQrCode, GrowsWithTheTextAndRefusesTooMuch) {
    EXPECT_EQ(QrCode("ACE20123456789ABCDEFRELAY.TEST:8443").size(), 25);
    EXPECT_EQ(QrCode("{\"relay\":\"ace-lan://192.168.1.2:20000/mobile/v1\"}").size(), 33);
    EXPECT_EQ(QrCode(std::string(3391, 'A')).size(), 177);
    EXPECT_THROW(QrCode(std::string(3392, 'A')), std::length_error);
}

// 场景:把二维码画进终端。
// 期望:两行并一行,四周留够四格白边;黑白写死、不随终端主题变,每行画完恢复颜色。
TEST(MobileQrCode, FitsATerminalOfAnyTheme) {
    const auto lines = QrCode("ACE20123456789ABCDEF").lines();
    ASSERT_EQ(lines.size(), 15u);
    for (const auto& line : lines) {
        EXPECT_EQ(line.rfind("\x1b[38;5;16;48;5;231m    ", 0), 0u);
        EXPECT_EQ(line.substr(line.size() - 8), "    \x1b[0m");
    }
    EXPECT_EQ(lines.front().find("\xe2"), std::string::npos);
}

// 场景:中文 Windows 的老控制台(conhost,新宋体,默认 120x30),以及更大、更小的窗口。
// 期望:放得下就只用空格加背景色,每格两个空格,逐格与图案一致;30 行的窗口用窄白边,连同提示和光标正好放下;
// 放不下才用半高字符,而且只用下半格。
// 回归:以前用上半格字符,这种字体里没有,画成空框,整张码扫不出来。
TEST(MobileQrCode, NeedsNoGlyphTheConsoleFontMayLack) {
    const QrCode code("ACE20123456789ABCDEF");
    for (const auto& [columns, rows, margin] : {std::tuple{120, 30, 2}, {58, 31, 4}, {50, 27, 2}}) {
        const auto lines = code.lines(columns, rows);
        ASSERT_EQ(lines.size(), static_cast<size_t>(21 + 2 * margin));
        for (size_t y = 0; y < lines.size(); ++y) {
            std::string drawn, wanted;
            bool black = false;
            for (size_t i = 0; i < lines[y].size();) {
                if (lines[y][i] == '\x1b') {
                    const auto end = lines[y].find('m', i);
                    black = lines[y].substr(i, end - i).find("48;5;16") != std::string::npos;
                    i = end + 1;
                } else {
                    ASSERT_EQ(lines[y][i++], ' ');
                    drawn += black ? '#' : '.';
                }
            }
            for (int x = -margin; x < 21 + margin; ++x)
                wanted += code.dark(x, static_cast<int>(y) - margin) ? "##" : "..";
            EXPECT_EQ(drawn, wanted) << columns << 'x' << rows << " 第 " << y << " 行";
        }
    }
    for (const auto& [columns, rows] : {std::pair{49, 60}, {120, 26}, {80, 24}, {0, 0}}) {
        const auto lines = code.lines(columns, rows);
        ASSERT_EQ(lines.size(), 15u) << columns << 'x' << rows;
        std::string all;
        for (const auto& line : lines) all += line;
        EXPECT_NE(all.find(u8"\u2584"), std::string::npos);
        for (const auto* missing : {u8"\u2580", u8"\u2588"}) EXPECT_EQ(all.find(missing), std::string::npos);
    }
}

class MobilePhones : public testing::Test {
protected:
    acecode_test::MemoryTestHome home{"mobile-phones"};
    std::string data = (home.root() / ".acecode").string();
    std::ostringstream out;
    std::atomic<bool> stopped{false};
    // 账号服务由脚本代答,不联网。
    std::vector<std::pair<std::string, Json>> asked;
    std::vector<std::string> tokens;
    web::DesktopAccount::Reply service{200, Json::object()};
    TerminalAccount account{data, [this](const std::string& path, const Json& body, const std::string& token) {
        asked.push_back({path, body});
        tokens.push_back(token);
        return service;
    }};
    PhoneTerminal terminal() {
        // 没人扫就会一直等。等过头算用例失败,不要挂住整组测试。
        const auto end = std::chrono::steady_clock::now() + 30s;
        return {out, data, false, [this, end](std::chrono::milliseconds time) {
            std::this_thread::sleep_for(std::min(time, 20ms));
            return !stopped && std::chrono::steady_clock::now() < end;
        }};
    }
    std::string phones(const std::vector<std::string>& arguments) {
        out.str("");
        code = manage_phones(terminal(), arguments, home.workspace_cwd("project"), account);
        return out.str();
    }
    int code = -1;
    // 后台与中继那一头:有人等二维码就放出来。issued 在放出之前、drawn 在终端画出之后调用。
    // 短码画完就从库里消失,所以由这里记着,不能让「手机」另外去库里读:读晚了就拿不到。
    using Step = std::function<void(Database&, LocalPairing&, const std::string& code)>;
    JoiningThread answer(Step issued, Step drawn = {}) {
        { Database db(data, Database::Scope::LocalNetwork); LocalPairing(db).setRemote("wss://relay.test/mobile/v1"); }
        return JoiningThread([this, issued, drawn](StopToken stop) {
            Database db(data, Database::Scope::LocalNetwork);
            LocalPairing local(db);
            std::string code;
            while (!stop.stop_requested()) {
                local.publishRemote(now());
                const auto offer = db.get("offer");
                if (offer.contains("code") && !flag(offer, "placed")) {
                    code = text(offer, "code");
                    issued(db, local, code);
                    local.placed(text(offer, "find"));
                } else if (drawn && !code.empty() && flag(offer, "placed") && !offer.contains("code")) {
                    drawn(db, local, std::exchange(code, {}));
                }
                std::this_thread::sleep_for(5ms);
            }
        });
    }
    // 手机扫到短码后打开中继上的邀请,再拿里面的口令换授权。
    static void redeem(Database& db, LocalPairing& local, const std::string& code, const std::string& phone) {
        const Ticket ticket(code);
        const auto invitation = ticket.open(text(db.get("offer"), "packet"), now());
        EXPECT_TRUE(local.redeem(text(invitation, "invite"), phone, now()));
    }
};

// 场景:运行 pair,手机扫码成功。
// 期望:画出二维码,配对后自己结束;手机得到的是「全部内容」的授权,和桌面弹窗一样。
TEST_F(MobilePhones, PairsAPhoneFromTheTerminal) {
    auto host = answer([](Database&, LocalPairing&, const std::string& code) { EXPECT_EQ(code.substr(0, 4), "ACE2"); },
                       [](Database& db, LocalPairing& local, const std::string& code) {
                           redeem(db, local, code, std::string(64, 'a'));
                       });
    EXPECT_EQ(show_invitation(terminal()), 0);
    EXPECT_NE(out.str().find("\x1b[38;5;16;48;5;231m"), std::string::npos);
    EXPECT_NE(out.str().find(u8"已配对"), std::string::npos);
    Database db(data, Database::Scope::LocalNetwork);
    const auto rows = LocalPairing(db).devices();
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_TRUE(flag(rows[0], "everything"));
}

// 场景:二维码开着时按 Ctrl+C。
// 期望:立刻退出,这张码当场作废,不留到三分钟后。
TEST_F(MobilePhones, CtrlCVoidsTheCode) {
    std::atomic<int> codes{0};
    auto host = answer([&codes](Database&, LocalPairing&, const std::string&) { ++codes; });
    JoiningThread user([this, &codes](StopToken stop) {
        while (!stop.stop_requested() && !codes) std::this_thread::sleep_for(5ms);
        std::this_thread::sleep_for(100ms);
        stopped = true;
    });
    EXPECT_EQ(show_invitation(terminal()), 130);
    Database db(data, Database::Scope::LocalNetwork);
    for (const auto* key : {"opening", "invite", "offer"}) EXPECT_TRUE(db.get(key).empty()) << key;
}

// 场景:没人扫,二维码到期;之后别处(桌面弹窗或另一个终端)又出了一张新码。
// 期望:到期自动换一张、画在原来的位置;被别处顶掉时停下来说明,不把别处那张再顶掉。
TEST_F(MobilePhones, RenewsAnExpiredCodeButNotAReplacedOne) {
    std::atomic<int> codes{0};
    const std::string elsewhere(32, 'e');
    auto host = answer([&](Database& db, LocalPairing& local, const std::string&) {
        if (++codes == 1) {
            // 两条记录同时到期。各算一次的话,中间跨秒就会差一秒,成了被别处顶掉的样子。
            const auto soon = now() + 1;
            for (const auto* key : {"invite", "offer"}) {
                auto record = db.get(key);
                record["expires"] = soon;
                db.put(key, record);
            }
        } else if (codes == 2) {
            local.begin(elsewhere, true, now());
        }
    });
    EXPECT_EQ(show_invitation(terminal()), 1);
    EXPECT_GE(codes, 2);
    const auto screen = out.str();
    EXPECT_NE(screen.find("\x1b[1A\x1b[J"), std::string::npos) << "第一张盖住「正在连接」那一行";
    EXPECT_NE(screen.find(u8"别处打开了新的二维码"), std::string::npos);
    Database db(data, Database::Scope::LocalNetwork);
    EXPECT_TRUE(text(db.get("opening"), "id") == elsewhere || text(db.get("offer"), "id") == elsewhere);
}

// 场景:中继不收这台电脑。
// 期望:说出具体原因并以失败退出,不一直转圈。
TEST_F(MobilePhones, SaysWhyThereIsNoCode) {
    { Database db(data, Database::Scope::LocalNetwork); }
    for (const auto& [why, words] : {std::pair{"account", u8"先登录"}, std::pair{"full", u8"已达上限"}}) {
        out.str("");
        JoiningThread relay([this, why = std::string(why)](StopToken stop) {
            Database db(data, Database::Scope::LocalNetwork);
            while (!stop.stop_requested()) {
                // 和真后台一样,一次等待只拒一次。不停地写会占着库,终端那头等不到锁。
                const auto opening = db.get("opening");
                if (!opening.empty() && text(opening, "refused").empty()) LocalPairing(db).refuse(why, now());
                std::this_thread::sleep_for(5ms);
            }
        });
        EXPECT_EQ(show_invitation(terminal()), 1);
        EXPECT_NE(out.str().find(words), std::string::npos) << out.str();
    }
}

// 场景:在没有界面的电脑上查看、撤销手机,关掉再打开手机连接。
// 期望:按配对先后编号;撤销的是编号对应的那台;关掉再打开,剩下的手机授权还在、不用重扫;编号不对不动任何手机。
TEST_F(MobilePhones, ListsRemovesAndSwitches) {
    EXPECT_NE(phones({}).find("acecode daemon pair"), std::string::npos);
    EXPECT_FALSE(std::filesystem::exists(Database::file(data, Database::Scope::LocalNetwork))) << "只是看一眼不该建库";
    Database db(data, Database::Scope::LocalNetwork);
    LocalPairing local(db);
    local.begin(std::string(32, 'b'), true, now());
    const auto grant = [](const std::string& id, int64_t since) {
        return Json{{"projects", Json::object()}, {"everything", true}, {"since", since}, {"grant", id}};
    };
    // 库里按手机公钥排,和配对先后正好相反。
    db.put("devices", {{std::string(64, 'a'), grant(std::string(32, '2'), 1700000000)},
                       {std::string(64, 'f'), grant(std::string(32, '1'), 1600000000)}});
    auto list = phones({});
    EXPECT_NE(list.find(u8"已打开"), std::string::npos);
    EXPECT_LT(list.find("2020-09-1"), list.find("2023-11-1")) << list;
    for (const auto* wrong : {"0", "3", "x", "-1", "99999999999999999999"}) {
        phones({"remove", wrong});
        EXPECT_EQ(code, 1) << wrong;
    }
    EXPECT_EQ(db.get("devices").size(), 2u);
    EXPECT_EQ(phones({"remove", "1"}).find("2020-09-1"), std::string::npos);
    EXPECT_EQ(code, 0);
    EXPECT_TRUE(db.get("devices").contains(std::string(64, 'a')));
    EXPECT_NE(phones({"off"}).find(u8"已关闭"), std::string::npos);
    EXPECT_FALSE(local.needed(now()));
    EXPECT_NE(phones({"on"}).find(u8"已打开"), std::string::npos);
    EXPECT_TRUE(local.needed(now()));
    EXPECT_FALSE(local.waiting(now())) << "打开开关不该留下一张等着的码";
}

// 场景:后台自己启动过的文件夹(登记时带着「不在列表显示」),再用 phones add 加进来。
// 期望:变成手机和侧栏都看得到的项目。
TEST_F(MobilePhones, AddsAFolderAsAProject) {
    const auto projects = (home.root() / ".acecode" / "projects").string();
    const auto folder = home.workspace_cwd("project");
    desktop::ensure_workspace_metadata(projects, folder);
    desktop::WorkspaceRegistry before, after;
    before.scan(projects);
    EXPECT_TRUE(before.list().empty());
    EXPECT_NE(phones({"add"}).find("project"), std::string::npos);
    after.scan(projects);
    ASSERT_EQ(after.list().size(), 1u);
    EXPECT_EQ(after.list()[0].cwd, folder);
}

// 场景:没有界面的后台先接着手机,桌面版随后打开,又关掉。
// 期望:桌面版一来就让给它,它走了再接回来;两边任何时候只有一个在接。
TEST_F(MobilePhones, TheDesktopAnswersFirst) {
    { Database db(data, Database::Scope::LocalNetwork); }
    PhoneLease plain(data, false);
    EXPECT_TRUE(plain.take());
    {
        PhoneLease desktop(data, true);
        EXPECT_FALSE(desktop.take()) << "还没让出来";
        EXPECT_FALSE(plain.take());
        EXPECT_TRUE(desktop.take());
        EXPECT_FALSE(plain.take());
        // 第二个桌面窗口自带后台,排队等着,不抢。
        PhoneLease second(data, true);
        EXPECT_FALSE(second.take());
        EXPECT_TRUE(desktop.take());
    }
    EXPECT_TRUE(plain.take());
}

// 场景:中继不收桌面版的账号(台数满了),普通后台却能连。
// 期望:桌面版退开后普通后台接手,不会被桌面版每隔两秒又要回去;桌面版重新被接受后恢复优先。
TEST_F(MobilePhones, ARefusedDesktopStepsAside) {
    { Database db(data, Database::Scope::LocalNetwork); }
    PhoneLease desktop(data, true), plain(data, false);
    EXPECT_TRUE(desktop.take());
    desktop.step_back();
    EXPECT_TRUE(plain.take());
    EXPECT_FALSE(desktop.take());
    EXPECT_TRUE(plain.take());
    desktop.accepted();
    EXPECT_FALSE(desktop.take());
    EXPECT_FALSE(plain.take());
    EXPECT_TRUE(desktop.take());
}
// 场景:没有界面的电脑第一次配对,先登录:第一次粘错授权码,第二次带着空格和换行粘对。
// 期望:给出的网址带本次的校验值,错了换一个新网址再来;登录只存下中继用的令牌,屏幕上不出现它;输入结束就放弃。
TEST_F(MobilePhones, SignsInFromTheTerminal) {
    const std::string token = "acm_" + std::string(43, 't');
    std::vector<std::string> lines{"wrong", "  right\r\n"};
    size_t given = 0;
    const auto ask = [&]() -> std::optional<std::string> {
        if (given == lines.size()) return std::nullopt;
        service = given ? web::DesktopAccount::Reply{200, {{"relay_token", token}, {"account", {{"username", "ace"}}}}}
                       : web::DesktopAccount::Reply{401, {{"error", "invalid_grant"}}};
        return lines[given++];
    };
    EXPECT_TRUE(account.name().empty());
    EXPECT_EQ(sign_in(terminal(), account, ask), 0);
    EXPECT_EQ(account.name(), "ace");
    ASSERT_EQ(asked.size(), 2u);
    for (const auto& [path, body] : asked) {
        EXPECT_EQ(path, "token");
        EXPECT_EQ(text(body, "redirect_uri"), "urn:acecode:terminal");
        EXPECT_NE(out.str().find("code_challenge=" + web::DesktopAccount::challenge(text(body, "code_verifier"))), std::string::npos);
    }
    EXPECT_EQ(text(asked[1].second, "code"), "right");
    EXPECT_NE(text(asked[0].second, "code_verifier"), text(asked[1].second, "code_verifier"));
    EXPECT_EQ(out.str().find(token), std::string::npos);
    EXPECT_EQ(sign_in(terminal(), account, ask), 1);

    // 列表里看得到账号;退出登录后令牌作废,本机也不留。
    EXPECT_NE(phones({}).find("ace"), std::string::npos);
    service = {204, Json()};
    phones({"logout"});
    EXPECT_EQ(code, 0);
    EXPECT_EQ(asked.back().first, "revoke");
    EXPECT_EQ(text(asked.back().second, "refresh_token"), token);
    EXPECT_TRUE(account.name().empty());
}

// 场景:账号服务连不上时粘贴授权码。
// 期望:报错而不是说授权码不对,也不当成已登录。
TEST_F(MobilePhones, TellsAnOutageFromAWrongCode) {
    account.page();
    service = {0, Json()};
    EXPECT_THROW(account.redeem("code"), std::runtime_error);
    EXPECT_TRUE(account.name().empty());
}

// 场景:后台线程反复来要中继凭证:没登录、正常、到期一半、服务不通、被管理员停用又恢复、在别处被退出登录。
// 期望:没登录不联网;凭证到一半才换,换不到就用到到期;停用时不给凭证并带上恢复时间,每分钟再问;令牌失效后本机的登录也清掉。
TEST_F(MobilePhones, KeepsAPassForTheRelay) {
    EXPECT_FALSE(account.pass("pc", 0).signed_in);
    EXPECT_TRUE(asked.empty());
    const std::string token = "acm_" + std::string(43, 't');
    service = {200, {{"relay_token", token}, {"account", {{"username", "ace"}}}}};
    account.page();
    ASSERT_TRUE(account.redeem("code"));
    asked.clear();
    service = {200, {{"pass", "one"}, {"expires_in", 1000}}};
    EXPECT_EQ(account.pass("pc", 1000).value, "one");
    EXPECT_EQ(tokens.back(), token);
    EXPECT_EQ(account.pass("pc", 1499).value, "one");
    EXPECT_EQ(asked.size(), 1u);
    service = {0, Json()};
    EXPECT_EQ(account.pass("pc", 1500).value, "one");
    EXPECT_EQ(account.pass("pc", 1559).value, "one");
    EXPECT_EQ(asked.size(), 2u);
    const auto late = account.pass("pc", 2000);
    EXPECT_TRUE(late.signed_in && late.value.empty() && !late.blocked);
    service = {403, {{"error", "blocked"}, {"until", 5000}}};
    EXPECT_EQ(account.pass("pc", 2060).blocked, 5000);
    service = {200, {{"pass", "two"}, {"expires_in", 1000}}};
    EXPECT_EQ(account.pass("pc", 2119).blocked, 5000);
    const auto back = account.pass("pc", 2120);
    EXPECT_TRUE(back.value == "two" && !back.blocked);
    service = {401, Json::object()};
    EXPECT_FALSE(account.pass("pc", 2620).signed_in);
    EXPECT_TRUE(account.name().empty());
}
} // namespace
} // namespace acecode::daemon
#endif
