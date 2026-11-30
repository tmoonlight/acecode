#pragma once

// config.json 的 network 段(代理设置)。启动加载、运行期刷新(其它 daemon 在
// 设置页保存后跟上)和设置页接口共用这一份解析;config.cpp 已到行数上限。

#include "config.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace acecode {

// 从 config.json 根对象读 network 段;没有该段时 cfg 保持默认值。proxy_mode 不是
// auto / off / manual 之一,或 manual 没有 proxy_url 时返回 false 并写 error,
// cfg 可能已被部分改写,调用方按失败处理。超出范围的探测超时只夹紧并记日志。
bool read_network_config(const nlohmann::json& root, NetworkConfig& cfg, std::string& error);

// 写回根对象。与默认值相同的字段省略,整段都是默认值时不写 network。
void write_network_config(nlohmann::json& root, const NetworkConfig& cfg);

} // namespace acecode
