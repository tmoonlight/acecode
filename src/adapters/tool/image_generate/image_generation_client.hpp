#pragma once

// 图像生成的 HTTP 客户端(openspec add-image-generation-tool)。
//
// 对接 OpenAI 兼容的 Images API 两个端点:
//   POST <base>/images/generations —— JSON,文生图
//   POST <base>/images/edits       —— multipart,图生图(image=@file)
//
//   GET <base>/images/results/<id> —— 已付费结果，可重试
// 响应解析与错误映射是纯函数(parse_image_response),不碰网络,单测直接喂
// 字符串。网络那层只负责发请求 + abort 轮询。

#include "utils/constants.hpp"

#include <atomic>
#include <string>
#include <vector>

namespace acecode::image_generation {

struct ImageRequest {
    std::string base_url;   // 已去掉尾部斜杠
    std::string api_key;
    std::string model;
    std::string prompt;
    // 空 = 文生图(generations);非空 = 图生图(edits),1..5 个本地文件路径。
    std::vector<std::string> reference_image_paths;
    int timeout_ms = constants::DEFAULT_IMAGE_TIMEOUT_MS;
    // Set only by local recovery state. A nonempty ID forbids POST.
    std::string download_id;
};

struct ImageResponse {
    bool ok = false;
    bool aborted = false;
    // 额度/限流类失败与网络失败要分开,用户与模型据此判断是等一会儿还是查配置。
    bool quota_error = false;
    std::string error;  // ok=false 时非空
    bool delivery_uncertain = false;
    std::string download_id;

    std::string b64_data;      // ok=true;不含 data URL 前缀
    std::string mime_type = "image/png";
    int width = 0;
    int height = 0;
    std::string revised_prompt;  // 上游改写后的提示词,可能为空
};

// 纯函数:把 HTTP 状态码 + 响应体解析成 ImageResponse。
// 传输失败时也可能已经收到 2xx 响应头，不能将残缺正文视为完整结果。
ImageResponse parse_image_response(int status_code,
                                   const std::string& body,
                                   const std::string& transport_error);

// 最多一次生成，之后仅按本次操作 ID 读取。取消时不再启动下一次传输。
ImageResponse execute_image_request(const ImageRequest& request,
                                    const std::atomic<bool>* abort_flag);

} // namespace acecode::image_generation
