#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace acecode::web {

// 一份列表响应的内容指纹(16 位十六进制)。页面定时取同一份列表时带上它上次拿到的
// 指纹;内容没变就只回一句「没变」,整份列表不用再传一遍,页面也不用再处理一遍。
// 用它的接口:侧栏会话列表、定时任务列表。
//
// 只认内容:同一个任务库由多个 daemon 共用、运行的「卡住」又是按读取时刻推导的,
// 按进程内的计数器判断会漏掉这两类变化。
//
// 名为 timestamp_ms 的字段不算进指纹:没有已读记录的会话,这个字段填的是「现在」,
// 每次请求都不一样。它只用来给状态排先后;状态真的变了,游标和已读 / 未读字段一定
// 跟着变。
std::string content_revision(const nlohmann::json& body);

} // namespace acecode::web
