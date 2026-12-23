#include <cpr/cprtypes.h>
#include <gtest/gtest.h>

#include "config/builtin_model_catalog.hpp"
#include "config/config.hpp"
#include "utils/constants.hpp"

#include <algorithm>
#include <cctype>

namespace acecode {

TEST(BuiltinModelCatalog, ClientMarkerOnlyDefaultsOnFirstPartyRequests) {
    for (const auto* base : {constants::ACEMODEL_API_BASE_URL, DesktopCatalog::endpoint}) {
        cpr::Header headers;
        add_acemodel_client_marker(headers, base);
        EXPECT_EQ(headers.at("X-ACE-Client"), "ACECode");
        cpr::Header configured{{"x-Ace-client", "custom"}};
        add_acemodel_client_marker(configured, base);
        ASSERT_EQ(configured.size(), 1u);
        EXPECT_EQ(configured.at("X-ACE-Client"), "custom");
    }
    cpr::Header external;
    add_acemodel_client_marker(external, "https://acecode.cc.example.org/aceapi/v1");
    EXPECT_TRUE(external.empty());
}

// 场景:所有界面共享的 ACEModel 定义包含固定端点、凭据来源和内置模型。
TEST(BuiltinModelCatalog, AceModelCanonicalMetadata) {
    const ProviderEntry& provider = acemodel_catalog_provider();

    EXPECT_EQ(provider.id, "acemodel");
    EXPECT_EQ(provider.name, "ACEModel");
    ASSERT_TRUE(provider.base_url.has_value());
    EXPECT_EQ(*provider.base_url, constants::ACEMODEL_API_BASE_URL);
    ASSERT_EQ(provider.env.size(), 1u);
    EXPECT_EQ(provider.env[0], "ACEMODEL_API_KEY");
    EXPECT_TRUE(provider.openai_compatible);
    ASSERT_EQ(provider.models.size(), 3u);
    EXPECT_EQ(provider.models[0].id, "moonlight");
    EXPECT_EQ(provider.models[1].id, "starrylight");
    EXPECT_EQ(provider.models[2].id, "aurora");
    for (const auto& model : provider.models) {
        ASSERT_TRUE(model.context.has_value());
        EXPECT_EQ(*model.context, 250000);
        EXPECT_TRUE(model.tool_call);
        EXPECT_TRUE(model.attachment);
        EXPECT_EQ(model_capability_tags(model),
                  (std::vector<std::string>{"vision", "tool_use"}));
    }
}

// 场景:外部 catalog 使用不同大小写时仍被识别为同一个 ACEModel 身份。
TEST(BuiltinModelCatalog, AceModelIdentityIsCaseInsensitive) {
    EXPECT_TRUE(is_acemodel_provider_id("acemodel"));
    EXPECT_TRUE(is_acemodel_provider_id("ACEModel"));
    EXPECT_FALSE(is_acemodel_provider_id("ace-model"));
}

// 场景:探测和运行时可用同一份规范模型元数据，并只匹配固定官方端点。
TEST(BuiltinModelCatalog, AceModelLookupAndEndpointIdentityAreCanonical) {
    const ModelEntry* aurora = find_acemodel_catalog_model("AURORA");
    ASSERT_NE(aurora, nullptr);
    ASSERT_TRUE(aurora->context.has_value());
    EXPECT_EQ(*aurora->context, 250000);
    EXPECT_EQ(find_acemodel_catalog_model("unknown"), nullptr);

    std::string uppercase_url = constants::ACEMODEL_API_BASE_URL;
    std::transform(uppercase_url.begin(), uppercase_url.end(), uppercase_url.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    EXPECT_TRUE(is_acemodel_base_url(" " + uppercase_url + "/ "));
    EXPECT_FALSE(is_acemodel_base_url("https://gateway.example/v1"));
}

// 触发场景:同一个 ACEModel 服务有两个地址:内置目录用的地址,和桌面登录后账号模型
//           用的地址(DesktopCatalog::endpoint)。用户也可能把后者手填进模型设置。
// 期望行为:两个地址都算 ACEModel 服务,写法上的大小写、默认端口、结尾斜杠、查询
//           参数不影响判断;只是长得像的主机、别的端口、别的路径、明文 http 不算。
// 回归:只认目录地址时,凡是「按地址认 ACEModel」的策略(会话缓存键、限流封顶、
//       上下文窗口兜底)对另一个地址全部失效,手填 acecode.cc 的缓存命中率掉到 11%。
TEST(BuiltinModelCatalog, BothServiceAddressesAreAceModel) {
    EXPECT_TRUE(is_acemodel_base_url(DesktopCatalog::endpoint));
    EXPECT_TRUE(is_acemodel_base_url(" HTTPS://ACECODE.CC/aceapi/v1/ "));
    EXPECT_TRUE(is_acemodel_base_url("https://acecode.cc:443/aceapi/v1"));
    EXPECT_TRUE(is_acemodel_base_url("https://GE.BIGJUAN.XYZ:443/aceapi/v1/"));
    EXPECT_FALSE(is_acemodel_base_url("https://acecode.cc:8443/aceapi/v1"));
    EXPECT_FALSE(is_acemodel_request_url("https://acecode.cc:443:443/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_base_url("https://acecode.cc/aceapi/v10"));
    EXPECT_FALSE(is_acemodel_base_url("https://customers.acecode.cc/aceapi/v1"));

    const std::string account = DesktopCatalog::endpoint;
    const std::string catalog = constants::ACEMODEL_API_BASE_URL;
    for (const auto& base : {account, catalog}) {
        EXPECT_TRUE(is_acemodel_request_url(base + "/responses", "/responses"));
        EXPECT_TRUE(is_acemodel_request_url(base + "/chat/completions?x=1", "/chat/completions"));
        EXPECT_FALSE(is_acemodel_request_url(base + "/responses", "/chat/completions"));
        EXPECT_FALSE(is_acemodel_request_url(base + "/responses/extra", "/responses"));
        EXPECT_FALSE(is_acemodel_request_url(base + "/models", "/responses"));
    }
    EXPECT_TRUE(is_acemodel_request_url("https://ACECODE.CC:443/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_request_url("http://acecode.cc/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_request_url("https://acecode.cc:8443/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_request_url("https://acecode.cc.evil.test/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_request_url("https://acecode.cc@evil.test/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_request_url("https://evil.test/acecode.cc/aceapi/v1/responses", "/responses"));
    EXPECT_FALSE(is_acemodel_request_url("", "/responses"));
}

} // namespace acecode
