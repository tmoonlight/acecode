#pragma once

#include <string>

namespace acecode {

// 用户写进文件的批注署的名字:系统账户的显示名(如「张伟」),没有就用登录名。UTF-8,第一次用时取一次。
const std::string& system_user_name();

// 从取到的两个名字里选。两头的空白和控制字符去掉;都空时返回 "User"。
std::string preferred_user_name(const std::string& display, const std::string& login);

} // namespace acecode
