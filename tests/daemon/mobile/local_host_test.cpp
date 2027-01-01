#ifdef ACECODE_ENABLE_MOBILE_REMOTE
// 局域网手机连接:手机看到的内容与电脑侧栏一致,以及配对、换地址、确认请求这几条链路。
// 夹具见 test_support/daemon/mobile_local_host.hpp,输入框相关的用例在 composer_test.cpp。
#include "daemon/mobile/lan.hpp"
#include "daemon/mobile/lan_identity.hpp"
#include "test_support/daemon/mobile_local_host.hpp"
#include "utils/cwd_hash.hpp"
#include <ace_host/local_pairing.hpp>
#include <ace_mobile/client.hpp>
#include <ace_mobile/ticket.hpp>
#include <ace_mobile/transport.hpp>
#include <asio.hpp>
#include <gtest/gtest.h>
#include <fstream>
#include <map>

namespace acecode::daemon {
namespace {
// 触发场景:授权「全部项目」的手机拉会话列表。
// 期望行为:两个项目与「任务」都在,完全访问权限(YOLO)的会话和定时任务也看得到,顺序就是电脑侧栏的
// 顺序;已归档的和子代理的会话电脑上不列,手机也不列。以前 YOLO 会话在手机上整个消失。
TEST_F(MobileLocalHost, CatalogShowsWhatTheDesktopSidebarShows) {
    store(project, "s1");
    store(project, "s2", [](SessionMeta& meta) { meta.permission_mode = "yolo"; });
    store(project, "s3", [](SessionMeta& meta) { meta.archived = true; });
    store(project, "s4", [](SessionMeta& meta) { meta.parent_session_id = "s1"; });
    store(other, "s5", [](SessionMeta& meta) { meta.loop_id = "nightly"; });
    store_task("task1");
    SessionBridge bridge(services(), everything());
    const auto catalog = ask(bridge, {{"type", "list"}});
    EXPECT_TRUE(flag(catalog, "ordered"));
    ASSERT_EQ(catalog.at("workspaces").size(), 3u);
    EXPECT_EQ(text(catalog.at("workspaces").back(), "id"), "tasks");
    const auto& rows = catalog.at("sessions");
    EXPECT_EQ(rows.size(), 4u);
    EXPECT_EQ(text(find(rows, "s2"), "mode"), "yolo");
    EXPECT_FALSE(find(rows, "s1").empty());
    EXPECT_TRUE(flag(find(rows, "s5"), "scheduled"));
    EXPECT_EQ(text(find(rows, "task1"), "workspace"), "tasks");

    // 授权之后才加进电脑的项目,不用重新扫码。
    const auto added = home.workspace_cwd("added");
    workspaces.register_new(projects, added);
    EXPECT_EQ(ask(bridge, {{"type", "list"}}).at("workspaces").size(), 4u);
}

// 触发场景:手机只被授权了一个项目(包括升级前就配对好的旧授权)。
// 期望行为:只看得到、只打得开这个项目的会话;别的项目和「任务」既不列出,指名去打开也被拒绝。
TEST_F(MobileLocalHost, SingleProjectGrantCannotReachAnythingElse) {
    store(project, "s1");
    store(other, "secret");
    store_task("task1");
    SessionBridge bridge(services(), only(project));
    const auto catalog = ask(bridge, {{"type", "list"}});
    ASSERT_EQ(catalog.at("workspaces").size(), 1u);
    ASSERT_EQ(catalog.at("sessions").size(), 1u);
    const auto workspace = text(catalog.at("workspaces").at(0), "id");
    for (const auto& id : {"secret", "task1"}) {
        const auto reply = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", id}});
        EXPECT_EQ(text(reply, "error"), "denied") << id;
    }
    EXPECT_EQ(text(ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", "tasks"}, {"session", "task1"}}),
                   "error"), "denied");
    EXPECT_EQ(text(ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", "tasks"}, {"text", "x"}}),
                   "error"), "denied");
}

// 触发场景:公网中继那一套授权(另一个授权库)。
// 期望行为:保持原来较窄的范围,YOLO 与定时任务会话不出现也打不开;这次放开的只有局域网。
TEST_F(MobileLocalHost, RelayGrantStillHidesFullAccessSessions) {
    store(project, "s1");
    store(project, "s2", [](SessionMeta& meta) { meta.permission_mode = "yolo"; });
    store(project, "s3", [](SessionMeta& meta) { meta.loop_id = "nightly"; });
    Database relay(data, Database::Scope::Relay);
    SessionBridge bridge({*registry, *client, *server, relay, jobs}, only(project));
    const auto catalog = ask(bridge, {{"type", "list"}});
    ASSERT_EQ(catalog.at("sessions").size(), 1u);
    const auto workspace = text(catalog.at("workspaces").at(0), "id");
    for (const auto& id : {"s2", "s3"}) {
        EXPECT_EQ(text(ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", id}}),
                       "error"), "denied") << id;
    }
}

// 触发场景:容器里的 ACECode 当「云电脑」用,手机经中继连上,扫一次码授权全部内容。
// 期望行为:虽然走的是中继那个授权库,看到的和电脑侧栏一样(含 YOLO 与定时任务),新会话默认自动模式;
// 同一个库在没有标成云电脑之前仍是窄范围,「全部项目」的授权也不生效。
TEST_F(MobileLocalHost, CloudComputerMirrorsTheDesktopThroughTheRelay) {
    store(project, "s1");
    store(project, "s2", [](SessionMeta& meta) { meta.permission_mode = "yolo"; });
    store(other, "s3", [](SessionMeta& meta) { meta.loop_id = "nightly"; });
    Database relay(data, Database::Scope::Relay);
    const BridgeServices through{*registry, *client, *server, relay, jobs};
    {
        SessionBridge narrow(through, everything());
        EXPECT_TRUE(ask(narrow, {{"type", "list"}}).at("sessions").empty());
    }
    Grants(relay).cloud({"ws://192.168.1.2:8765/mobile/v1", "ws://relay:8765/mobile/v1", randomId(32), "云电脑"});
    SessionBridge bridge(through, everything());
    const auto catalog = ask(bridge, {{"type", "list"}});
    EXPECT_TRUE(flag(catalog, "ordered"));
    EXPECT_EQ(catalog.at("sessions").size(), 3u);
    const auto created = ask(bridge, {{"type", "create"}, {"operation", randomId()},
                                      {"workspace", digest(project).substr(0, 32)}, {"text", "x"}});
    ASSERT_EQ(text(created, "state"), "committed") << created.dump();
    const auto entry = registry->acquire(text(created, "created"));
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->perm->mode(), PermissionMode::Auto);
}

// 触发场景:手机打开一个 YOLO 的「任务」会话,再把它改成自动模式。
// 期望行为:能打开并收到当前权限;改完电脑上的会话真的变了,新权限再推回手机;不认识的权限名被拒绝。
TEST_F(MobileLocalHost, OpensFullAccessTaskAndChangesItsMode) {
    store_task("task1");
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const Json target = {{"watch", "w"}, {"workspace", "tasks"}, {"session", "task1"}};
    auto request = target;
    request["type"] = "watch";
    ASSERT_EQ(text(ask(bridge, request), "type"), "snapshot");
    const auto mode = [](const Json& frame) { return text(frame, "type") == "mode"; };
    EXPECT_EQ(text(wait(bridge, mode), "mode"), "yolo");
    request["type"] = "permission";
    request["mode"] = "auto";
    EXPECT_TRUE(bridge.handle(request).empty());
    EXPECT_EQ(text(wait(bridge, mode), "mode"), "auto");
    EXPECT_EQ(registry->permission_mode("task1"), PermissionMode::Auto);
    for (const auto& bad : {"plan", "root", ""}) {
        request["mode"] = bad;
        EXPECT_EQ(text(bridge.handle(request).at(0), "type"), "error") << bad;
    }
    EXPECT_EQ(registry->permission_mode("task1"), PermissionMode::Auto);
}

// 触发场景:手机新建会话:不带权限、选了默认权限、在「任务」里建。
// 期望行为:不带权限就是自动模式;选了什么就是什么;「任务」会话有自己的目录,不落进任何项目。
TEST_F(MobileLocalHost, NewSessionsUseThePhoneModeAndDefaultToAuto) {
    SessionBridge bridge(services(), everything());
    const auto catalog = ask(bridge, {{"type", "list"}});
    const auto workspace = digest(project).substr(0, 32);
    const auto create = [&](Json extra) {
        extra.update({{"type", "create"}, {"operation", randomId()}, {"text", "hello"}});
        model->push_text("done");
        const auto reply = ask(bridge, extra);
        EXPECT_EQ(text(reply, "state"), "committed") << reply.dump();
        return registry->acquire(text(reply, "created"));
    };
    const auto plain = create({{"workspace", workspace}});
    ASSERT_TRUE(plain);
    EXPECT_EQ(plain->perm->mode(), PermissionMode::Auto);
    EXPECT_EQ(plain->workspace_hash, compute_cwd_hash(project));
    const auto asking = create({{"workspace", workspace}, {"mode", "default"}});
    ASSERT_TRUE(asking);
    EXPECT_EQ(asking->perm->mode(), PermissionMode::Default);
    const auto task = create({{"workspace", "tasks"}, {"mode", "yolo"}});
    ASSERT_TRUE(task);
    EXPECT_TRUE(task->no_workspace);
    EXPECT_NE(task->cwd, project);
    EXPECT_EQ(task->perm->mode(), PermissionMode::Yolo);
    EXPECT_FALSE(task->perm->is_dangerous());
}

// 触发场景:手机开着会话,看着模型连写两个文件再回复。
// 期望行为:每次工具调用在手机上只有一行,开始时出现、结束后同一行换成「新建 某文件」。以前调用、开始、结果
// 各占一行,写两个文件显示成六行 file_write。
TEST_F(MobileLocalHost, EachToolCallIsOneLiveRow) {
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto workspace = digest(project).substr(0, 32);
    model->push_text("ready");
    const auto session = text(ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                                           {"mode", "yolo"}, {"text", "hello"}}), "created");
    ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", session}});
    const auto idle = [](const Json& frame) { return text(frame, "kind") == "status" && !flag(frame, "busy"); };
    for (int i = 0; i < 300 && registry->acquire(session)->loop->is_busy(); ++i) std::this_thread::sleep_for(10ms);
    bridge.poll();
    for (const auto* name : {"one.md", "two.md"})
        model->push_tool_call("file_write", Json{{"file_path", (std::filesystem::path(project) / name).string()},
                                                 {"content", "x\n"}}.dump(), std::string("call-") + name);
    model->push_text("done");
    ask(bridge, {{"type", "send"}, {"operation", randomId()}, {"workspace", workspace}, {"session", session}, {"text", "write"}});
    std::map<std::string, std::vector<std::string>> rows;
    wait(bridge, [&](const Json& frame) {
        if (frame.contains("item") && text(frame.at("item"), "kind") == "tool")
            rows[text(frame.at("item"), "id")].push_back(text(frame.at("item"), "title"));
        return idle(frame);
    });
    ASSERT_EQ(rows.size(), 2u);
    for (const auto& [id, titles] : rows) {
        ASSERT_EQ(titles.size(), 2u) << id;
        EXPECT_EQ(titles.front().rfind("写入 ", 0), 0u) << titles.front();
        EXPECT_EQ(titles.back().rfind("新建 ", 0), 0u) << titles.back();
    }
}

// 触发场景:手机选一张图和一份文件,分段传完后和文字一起发出去建会话。
// 期望行为:会话收到的用户消息带上这两个附件,磁盘上的内容与手机发的相同,手机那一行也列出文件名;
// 顺序不对的分段要求从头传,没传完就发送会被拒绝且不留下半个会话;传过的附件只能用一次。
TEST_F(MobileLocalHost, PhotosAndFilesArriveWithTheMessage) {
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto workspace = digest(project).substr(0, 32);
    const auto send = [&](const std::string& id, const std::string& name, const std::string& bytes, size_t from, size_t to) {
        return ask(bridge, {{"type", "upload"}, {"id", id}, {"name", name}, {"mime", "text/plain"}, {"offset", from},
                            {"size", bytes.size()}, {"data", MobileLocalHost::bytes(bytes.substr(from, to - from))}});
    };
    const auto create = [&](const Json& ids) {
        return ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                            {"text", "look at these"}, {"attachments", ids}});
    };
    const std::string notes = "first line\nsecond line\n", log(700, 'x');
    const auto one = randomId(), two = randomId();
    EXPECT_EQ(send(one, "../../notes.txt", notes, 0, 10).at("offset"), 10u);
    EXPECT_EQ(text(create(Json::array({one})), "error"), "bad_request");
    EXPECT_TRUE(ask(bridge, {{"type", "list"}}).at("sessions").empty());
    EXPECT_EQ(send(one, "notes.txt", notes, 10, notes.size()).at("offset"), notes.size());
    EXPECT_EQ(text(send(two, "run.log", log, 100, 700), "error"), "restart");
    send(two, "run.log", log, 0, 100);
    send(two, "run.log", log, 100, 700);
    model->push_text("seen");
    const auto created = create(Json::array({one, two}));
    ASSERT_EQ(text(created, "state"), "committed") << created.dump();
    EXPECT_EQ(text(create(Json::array({one})), "error"), "bad_request");
    const auto session = text(created, "created");
    auto snapshot = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", session}});
    Json row;
    for (const auto& item : snapshot.at("items")) if (text(item, "kind") == "user") row = item;
    if (row.is_null()) row = wait(bridge, [](const Json& frame) {
        return frame.contains("item") && text(frame.at("item"), "kind") == "user"; }).at("item");
    EXPECT_EQ(text(row, "text"), "look at these");
    EXPECT_EQ(row.at("attachments"), Json::array({"notes.txt", "run.log"}));
    const auto stored = std::filesystem::path(SessionStorage::get_project_dir(project)) / "attachments" / session;
    std::string found;
    for (const auto& item : std::filesystem::recursive_directory_iterator(stored))
        if (item.is_regular_file() && item.file_size() == notes.size()) {
            std::ifstream stream(item.path(), std::ios::binary);
            found.assign(std::istreambuf_iterator<char>(stream), {});
        }
    EXPECT_EQ(found, notes);
}

// 触发场景:会话写出一份报告(超过一段的大小),手机要把它取回来分享。
// 期望行为:回合结束后推一份产物列表,内容与摘要面板的「产物」一致,代码文件不算;文件按编号分段取,拼起来
// 与磁盘上逐字节相同;不在列表里的编号、已经删掉的文件都取不到,手机也不能直接报路径。
TEST_F(MobileLocalHost, ProducedFilesAreListedAndFetchedInPieces) {
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto report = (std::filesystem::path(project) / "report.md").string();
    const auto code = (std::filesystem::path(project) / "main.cpp").string();
    std::string body;
    while (body.size() < 500 * 1024) body += "第 " + std::to_string(body.size()) + " 行\n";
    model->push_tool_call("file_write", Json{{"file_path", report}, {"content", body}}.dump());
    model->push_tool_call("file_write", Json{{"file_path", code}, {"content", "int main() {}\n"}}.dump());
    model->push_text("done");
    const auto workspace = digest(project).substr(0, 32);
    const auto created = ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                                      {"mode", "yolo"}, {"text", "write a report"}});
    const auto session = text(created, "created");
    ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", session}});
    const auto list = wait(bridge, [](const Json& frame) {
        return text(frame, "type") == "outputs" && !frame.at("files").empty();
    });
    ASSERT_EQ(list.at("files").size(), 1u) << list.dump();
    const auto& row = list.at("files").at(0);
    EXPECT_EQ(text(row, "name"), "report.md");
    EXPECT_EQ(row.at("size"), body.size());

    const auto fetch = [&](const std::string& id, size_t offset) {
        return ask(bridge, {{"type", "fetch"}, {"watch", "w"}, {"file", id}, {"offset", offset}});
    };
    std::string received;
    int pieces = 0;
    while (received.size() < body.size() && pieces < 10) {
        const auto piece = fetch(text(row, "id"), received.size());
        ASSERT_TRUE(text(piece, "error").empty()) << text(piece, "error");
        received += contents(piece);
        ++pieces;
    }
    EXPECT_EQ(pieces, 4); // 64 KB 起,路快就翻倍。
    EXPECT_TRUE(received == body);
    EXPECT_EQ(text(fetch(randomId(), 0), "error"), "denied");
    EXPECT_EQ(text(fetch(report, 0), "error"), "denied");
    std::filesystem::remove(report);
    EXPECT_EQ(text(fetch(text(row, "id"), 0), "error"), "missing");
}

// 触发场景:默认权限的会话里模型要写文件,用户在手机上点「本次允许」。
// 期望行为:手机收到完整的文件名和内容,批准后文件真的写出来。以前这里只显示「请在电脑上处理」,
// 从手机开的任务一改文件就卡住。
TEST_F(MobileLocalHost, FileChangeIsApprovedFromThePhone) {
    SessionBridge bridge(services(), everything());
    ask(bridge, {{"type", "list"}});
    const auto file = (std::filesystem::path(project) / "note.txt").string();
    model->push_tool_call("file_write", Json{{"file_path", file}, {"content", "from the phone\n"}}.dump());
    model->push_text("done");
    const auto workspace = digest(project).substr(0, 32);
    const auto created = ask(bridge, {{"type", "create"}, {"operation", randomId()}, {"workspace", workspace},
                                      {"mode", "default"}, {"text", "write a note"}});
    const auto session = text(created, "created");
    auto snapshot = ask(bridge, {{"type", "watch"}, {"watch", "w"}, {"workspace", workspace}, {"session", session}});
    Json card;
    for (const auto& row : snapshot.at("pending")) card = row;
    if (card.is_null()) card = wait(bridge, [](const Json& frame) { return text(frame, "kind") == "request"; }).at("item");
    EXPECT_TRUE(flag(card, "safe"));
    EXPECT_EQ(text(card, "style"), "file");
    EXPECT_EQ(text(card, "directory"), file);
    EXPECT_EQ(text(card, "text"), "from the phone\n");
    EXPECT_FALSE(std::filesystem::exists(file));
    const auto reply = ask(bridge, {{"type", "decision"}, {"operation", randomId()}, {"workspace", workspace},
                                    {"session", session}, {"request", text(card, "request")}, {"choice", "allow"}});
    EXPECT_EQ(text(reply, "state"), "accepted");
    wait(bridge, [](const Json& frame) { return text(frame, "kind") == "status" && !flag(frame, "busy"); });
    EXPECT_TRUE(std::filesystem::exists(file));
}

// 触发场景:什么都没配过的电脑打开配对弹窗,手机扫码,帧经中继转进来;电脑的默认权限是 YOLO。
// 期望行为:自动用标准中继和自己生成的登记密钥;中继收下加密的邀请之后才出码,码只有 20 个字符;扫一次就配对,
// 看到电脑侧栏的全部内容(含完全访问权限的会话),也有输入框那批功能;只告诉手机中继地址,不提局域网,也不会
// 被标成「云电脑」。以前要先用命令行配中继和密钥,没配就只能走局域网,码有三百来个字符。
TEST_F(MobileLocalHost, OwnComputerIsReachedThroughTheRelayWithAShortCode) {
    store(project, "s1");
    store(project, "s2", [](SessionMeta& meta) { meta.permission_mode = "yolo"; });
    registry->set_default_permission_mode(PermissionMode::Yolo);
    const std::string away = standardRelay;
    LocalPairing local(*database);
    local.standard(away);
    const auto screen = randomId();
    local.begin(screen, false, now());
    local.announce({{"relay", "ace-lan://192.168.1.2:8888/mobile/v1"}, {"name", "Studio"}});
    EXPECT_FALSE(local.publish(now()));
    ASSERT_TRUE(local.publishRemote(now()));
    EXPECT_EQ(text(local.status(screen, {}, now()), "state"), "opening");
    const auto offer = local.offer(now());
    local.placed(text(offer, "find"));
    const auto invitation = local.status(screen, {}, now()).at("invitation");
    ASSERT_EQ(text(invitation, "code").size(), 20u);
    const Ticket ticket(text(invitation, "code"));
    ASSERT_EQ(ticket.id(), text(offer, "find"));
    const auto scanned = ticket.open(text(offer, "packet"), now());
    const auto host = text(scanned, "host"), key = text(scanned, "key");
    ASSERT_EQ(host, text(database->get("config"), "host"));

    // 中继只加一个连接编号,其余原样转发。
    HostRouter router(*database, database->get("config"), [this](const Json& grant) {
        return std::make_unique<SessionBridge>(services(), grant);
    });
    const auto route = randomId();
    const auto relayed = [&](Json frame) {
        frame["route"] = route;
        return router.receive(frame);
    };
    const auto ask = [&](PhoneTransport& phone, const Json& request) {
        const auto out = relayed(phone.send(request));
        return out.empty() ? Json::object() : phone.receive(text(out.at(0), "packet"));
    };
    const auto seed = Identity::generate();
    PhoneTransport phone(seed);
    phone.confirm(text(relayed(phone.connect(host, key)).at(0), "packet"));
    auto greeting = hello();
    greeting["invite"] = scanned.at("invite");
    const auto welcome = ask(phone, greeting);
    ASSERT_EQ(text(welcome, "type"), "welcome") << welcome.dump();
    EXPECT_EQ(welcome.at("endpoints"), Json::array({away}));
    EXPECT_TRUE(allowed(welcome, "composer") && allowed(welcome, "permission") && allowed(welcome, "desk"));
    const auto catalog = ask(phone, {{"type", "list"}});
    ASSERT_EQ(catalog.at("sessions").size(), 2u) << catalog.dump();
    EXPECT_EQ(text(find(catalog.at("sessions"), "s2"), "mode"), "yolo");
    EXPECT_EQ(text(local.status(screen, {}, now()), "state"), "paired");

    // 触发场景:在电脑上关掉「允许手机连接」,再打开。
    // 期望行为:关掉时连接直接结束,不说「已撤销」;打开后同一部手机不用重新扫码就连上。以前关掉时会告诉手机
    // 「已撤销」,手机把整台电脑忘掉,再打开也回不来,只能重新配对。
    Grants(*database).disable();
    EXPECT_FALSE(local.needed(now()));
    const auto cut = router.poll();
    ASSERT_EQ(cut.size(), 1u) << cut.dump();
    EXPECT_EQ(text(cut.at(0), "type"), "drop");
    const auto reconnect = [&] {
        const auto way = randomId();
        const auto pass = [&](Json frame) {
            frame["route"] = way;
            return router.receive(frame);
        };
        PhoneTransport again(seed);
        again.confirm(text(pass(again.connect(host, key)).at(0), "packet"));
        const auto out = pass(again.send(hello()));
        return text(out.at(0), "type") == "drop" ? Json("dropped") : Json(text(again.receive(text(out.at(0), "packet")), "type"));
    };
    EXPECT_EQ(reconnect(), "dropped");
    local.begin(randomId(), true, now());
    EXPECT_EQ(reconnect(), "welcome");
}

// 手机那一端:真实的 TCP 连接 + 加密通道 + 共用核心,和 iPhone 走同一份 C++ 代码。
class Phone {
public:
    explicit Phone(std::string seed) : link_(seed), stream_(context_) {}
    bool connect(const std::string& ip, int port, const Json& invitation, bool pairing) {
        asio::error_code ec;
        stream_.connect({asio::ip::make_address(ip), static_cast<uint16_t>(port)}, ec);
        if (ec) return false;
        send(link_.connect(text(invitation, "host"), text(invitation, "key")).dump());
        link_.confirm(text(Json::parse(receive()), "packet"));
        auto greeting = hello();
        if (pairing) greeting["invite"] = invitation.at("invite");
        send(link_.sealed(greeting.dump()));
        return true;
    }
    // 收到指定类型的帧为止,期间把核心要求回的请求都发出去。
    Json until(const std::string& type) {
        for (int i = 0; i < 50; ++i) {
            const auto record = receive();
            const auto frame = unpack(link_.opened(isRecord(record) ? record : text(Json::parse(record), "packet")));
            for (const auto& effect : core.receive(frame)) send(link_.sealed(effect.dump()));
            if (text(frame, "type") == type) return frame;
        }
        throw std::runtime_error("missing " + type);
    }
    void perform(const Json& action) {
        for (const auto& effect : core.action(action)) send(link_.sealed(effect.dump()));
    }
    Client core;
private:
    void send(const std::string& body) {
        const auto length = htonl(static_cast<uint32_t>(body.size()));
        asio::write(stream_, asio::buffer(&length, sizeof(length)));
        asio::write(stream_, asio::buffer(body));
    }
    std::string receive() {
        uint32_t length = 0;
        asio::read(stream_, asio::buffer(&length, sizeof(length)));
        std::string body(ntohl(length), '\0');
        asio::read(stream_, asio::buffer(body));
        return body;
    }
    PhoneTransport link_;
    asio::io_context context_;
    asio::ip::tcp::socket stream_;
};

// 触发场景:电脑的主人没打开过局域网连接(默认),配对弹窗开着。
// 期望行为:电脑不监听局域网,Windows 也就不会弹防火墙询问;以前一打开配对弹窗就开始监听。
TEST_F(MobileLocalHost, LocalNetworkStaysClosedUnlessAskedFor) {
    LocalPairing local(*database);
    const auto id = randomId();
    local.begin(id, true, now());
    JoiningThread host([this](StopToken stop) { serve_local_phones(stop, *registry, *client, *server, data); });
    std::this_thread::sleep_for(1s);
    EXPECT_FALSE(database->get("config").contains("port"));
    EXPECT_EQ(text(local.status(id, {}, now()), "state"), "opening");
}

// 触发场景:局域网连接打开、中继关掉。电脑上点开配对(全部项目)→ 手机扫码连上 → 断开后用同一身份重连 → 电脑撤销授权。
// 期望行为:一次扫码就能看到会话;欢迎帧带电脑名称和两种地址(当前 IP、名字.local),电脑换 IP 后
// 手机才找得回来;重连不用再扫码;撤销后当场断开。
TEST_F(MobileLocalHost, PairsReconnectsAndRevokesOverTheRealNetwork) {
    const auto network = lan_network();
    if (!network) GTEST_SKIP() << "This machine has no private network";
    store_task("task1");
    LocalPairing local(*database);
    local.setDirect(true);
    const auto id = randomId();
    ASSERT_EQ(text(local.begin(id, true, now()), "state"), "opening");
    JoiningThread host([this](StopToken stop) { serve_local_phones(stop, *registry, *client, *server, data); });
    Json status;
    for (int i = 0; i < 100 && text(status, "state") != "qr"; ++i) {
        std::this_thread::sleep_for(50ms);
        status = local.status(id, {}, now());
    }
    ASSERT_EQ(text(status, "state"), "qr") << status.dump();
    const auto invitation = status.at("invitation");
    EXPECT_EQ(text(invitation, "name"), computer_name());
    const auto port = database->get("config").at("port").get<int>();
    {
        // 触发场景:另一个 ACECode(或别的程序)想占同一个端口,而且声明「允许重用地址」。
        // 期望行为:占不到。Windows 上照搬 reuse_address 的话两边都会成功,手机随机连到其中一个。
        asio::io_context context;
        asio::ip::tcp::acceptor thief(context, asio::ip::tcp::v4());
        thief.set_option(asio::ip::tcp::acceptor::reuse_address(true));
        asio::error_code ec;
        thief.bind({network->ip, static_cast<uint16_t>(port)}, ec);
        if (!ec) thief.listen(1, ec);
        EXPECT_TRUE(ec);
    }
#ifdef _WIN32
    // Hyper-V 与 WSL 每次开机都会占走一批系统动态端口,端口要长期保存,不能落在那一段。
    EXPECT_LT(port, 49152);
#endif
    const auto seed = Identity::generate();
    {
        Phone phone(seed);
        ASSERT_TRUE(phone.connect(network->ip.to_string(), port, invitation, true));
        phone.until("catalog");
        EXPECT_EQ(phone.core.view().at("sessions").size(), 1u);
        const auto& address = phone.core.view().at("computer");
        EXPECT_EQ(text(address, "name"), computer_name());
        EXPECT_EQ(address.at("endpoints").size(), lan_host_name().empty() ? 1u : 2u);
        EXPECT_EQ(address.at("endpoints").at(0), invitation.at("relay"));
        phone.perform({{"type", "watch"}, {"watch", "w"}, {"workspace", "tasks"}, {"session", "task1"}});
        phone.until("mode");
        EXPECT_EQ(text(phone.core.view(), "mode"), "yolo");
        EXPECT_TRUE(flag(phone.core.view(), "ready"));
    }
    ASSERT_EQ(text(local.status(id, {}, now()), "state"), "paired");
    ASSERT_TRUE(flag(local.devices().at(0), "everything"));
    // 用过的二维码再被别的手机扫到:连得上端口,但拿不到欢迎帧。
    Phone stranger(Identity::generate());
    ASSERT_TRUE(stranger.connect(network->ip.to_string(), port, invitation, true));
    EXPECT_ANY_THROW(stranger.until("welcome"));
    EXPECT_FALSE(flag(stranger.core.view(), "online"));
    ASSERT_EQ(local.devices().size(), 1u);
    Phone again(seed);
    ASSERT_TRUE(again.connect(network->ip.to_string(), port, invitation, false));
    again.until("catalog");
    EXPECT_TRUE(local.revoke(text(local.devices().at(0), "ref")));
    EXPECT_EQ(text(again.until("error"), "error"), "revoked");
    EXPECT_FALSE(flag(again.core.view(), "online"));
    // 没有已授权的手机了,电脑不再开着这个端口。
    asio::io_context context;
    bool closed = false;
    for (int i = 0; i < 40 && !closed; ++i) {
        std::this_thread::sleep_for(50ms);
        asio::error_code ec;
        asio::ip::tcp::socket(context).connect({network->ip, static_cast<uint16_t>(port)}, ec);
        closed = bool(ec);
    }
    EXPECT_TRUE(closed);
}
} // namespace
} // namespace acecode::daemon
#endif
