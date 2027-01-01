#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace acecode::web {

// 手机中继用的凭证:说明这台电脑属于哪个账号。只对中继有用,几小时后自己失效,
// 不能拿来读账号或扣钱包;账号令牌本身不出账号服务。
struct RelayPass {
    bool signed_in = false; // 登录着,但凭证可能暂时拿不到(value 为空)。
    std::string value;
    // 管理员停用了这个账号的手机连接,到这个时间(unix 秒)为止,0 是永久。
    std::optional<std::int64_t> blocked;
};

} // namespace acecode::web
