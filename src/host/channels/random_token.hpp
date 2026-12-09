#pragma once

#include <string>

namespace acecode::channels {

// 32 个十六进制字符的随机串(std::random_device)。用于 WhatsApp 配对码(取前 10 位,
// 用户要在终端照着敲,所以只用小写十六进制)、本机控制口令和配对用的凭据目录名。
std::string random_hex_token();

} // namespace acecode::channels
