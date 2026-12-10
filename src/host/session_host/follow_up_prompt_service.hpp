#pragma once

#include "config/config.hpp"
#include "follow_up_prompt.hpp"
#include "utils/joining_thread.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace acecode {

// 输入框预测消息的存盘(<data_dir>/follow-up-prompts.sqlite3)。每个会话只留最近一个
// 完成回合的结果,新回合覆盖旧回合;不写进会话记录,也不改会话的更新时间。
class FollowUpPromptStore {
public:
    explicit FollowUpPromptStore(std::string path);
    // 只有回合标识一致才返回。空串也是有效结果:模型认为没有合适的下一句。
    std::optional<std::string> find(const std::string& session_id,
                                    const std::string& completion_key) const;
    // 较早回合的结果不会覆盖较新回合的结果。
    bool save(const std::string& session_id, const std::string& completion_key,
              const std::string& prompt, std::int64_t now_ms) const;

private:
    std::string path_;
};

std::string follow_up_prompt_store_path();

struct FollowUpGenerationRequest {
    std::string session_id;
    std::string transcript_path;
    std::string model_name;
    std::shared_ptr<const AppConfig> config;
};

// 回合正常结束时生成一次预测并存盘;之后打开会话只读存盘结果,绝不再调用模型。
class FollowUpPromptService {
public:
    using Generator = std::function<std::optional<std::string>(
        const AppConfig&, const std::string& model_name, const FollowUpContext&,
        std::shared_ptr<const std::atomic<bool>> stop)>;

    explicit FollowUpPromptService(std::string store_path = follow_up_prompt_store_path(),
                                   Generator generator = {});
    ~FollowUpPromptService();
    FollowUpPromptService(const FollowUpPromptService&) = delete;
    FollowUpPromptService& operator=(const FollowUpPromptService&) = delete;

    // 同一会话同一时刻只生成一个;生成中又有回合结束,完成后再按最新回合补一次。
    void start(FollowUpGenerationRequest request);
    // 只读。这个会话正在生成时最多等 `wait`(刚结束的回合),然后读存盘结果。
    std::string lookup(const std::string& session_id, const std::string& completion_key,
                       std::chrono::milliseconds wait);
    void shutdown();

    struct State;

private:
    std::shared_ptr<State> state_;
    ReapingThreadSet threads_;
};

} // namespace acecode
