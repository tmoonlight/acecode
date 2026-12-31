#include "mobile_pairing_bridge.hpp"
#include "web_host.hpp"
#include <ace_host/local_pairing.hpp>

namespace acecode::desktop {
namespace {
using namespace ace::mobile;

Json respond(const std::string& req, const std::string& home) {
    const auto args = Json::parse(req);
    const auto& request = args.at(0);
    const auto action = text(request,"action");
    const auto id = text(request,"id");
    if (!identifier(id,32)) return {{"state","error"}};
    Database db(home, Database::Scope::LocalNetwork);
    LocalPairing local(db);
    if (action == "disable") {
        Grants(db).disable();
        return {{"state","disabled"}};
    }
    if (action == "cancel") {
        local.cancel(id);
        return {{"state","expired"}};
    }
    if (action == "revoke") {
        const bool removed = local.revoke(text(request,"ref"));
        return {{"removed",removed},{"devices",local.devices()}};
    }
    if (action == "begin") {
        auto result = local.begin(id,flag(request,"enable"),now());
        result["devices"] = local.devices();
        return result;
    }
    if (action == "status") {
        // No paths: the phone gets the whole sidebar.
        return local.status(id,{},now());
    }
    return {{"state","error"}};
}
} // namespace

MobilePairingBridge::MobilePairingBridge(WebHost& host, const std::string& home) {
    host.bind_async("aceDesktop_mobilePairing",
        [self = lifetime_.ref(*this), home](const std::string& req, WebHost::BindingReply reply) {
            bool started = false;
            self.with([&started, &req, &home, &reply](MobilePairingBridge& bridge) {
                started = bridge.workers_.spawn([req,home,reply] {
                    try {
                        reply(respond(req,home).dump());
                    } catch (...) {
                        reply(R"({"state":"error"})");
                    }
                });
            });
            if (!started) reply(R"({"state":"error"})");
        });
}
MobilePairingBridge::~MobilePairingBridge() {
    lifetime_.revoke();
    workers_.shutdown();
}
} // namespace acecode::desktop
