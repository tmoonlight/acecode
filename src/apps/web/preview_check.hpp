#pragma once

#include <crow.h>
#include <string_view>

namespace acecode::web {

// 对话文件链接先走对应预览路由的检查。文件可能随时被替换，不能缓存判断结果。
inline bool preview_check_only(const crow::request& req) {
    const auto* value = req.url_params.get("check_only");
    return value && std::string_view(value) == "1";
}

inline crow::response preview_check_passed() {
    crow::response response(204);
    response.add_header("Cache-Control", "no-store");
    return response;
}

} // namespace acecode::web
