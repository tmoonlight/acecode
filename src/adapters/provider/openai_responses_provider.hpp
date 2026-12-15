#pragma once

#include "openai_provider.hpp"
#include <functional>

namespace acecode {

// API-key Responses transport. Shared Chat normalization still owns history
// repair and attachment routing; wire encoding and streaming are independent.
class OpenAiResponsesProvider : public OpenAiCompatProvider {
public:
    using OpenAiCompatProvider::OpenAiCompatProvider;

    using AccountTokenSource = std::function<DesktopAccessToken(const std::string& rejected)>;
    void set_account_token_source(AccountTokenSource source) {
        account_token_ = std::move(source);
    }
    std::string request_url() const override;

    ChatResponse chat(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools) override;
    ChatResponse chat_cancellable(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools,
        const std::atomic<bool>* abort_flag) override;
    ChatResponse chat_for_compaction(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools,
        const std::atomic<bool>* abort_flag) override;
    ChatResponse chat_with_options(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools, const ChatRequestOptions& options,
        const std::atomic<bool>* abort_flag) override;
    void chat_stream(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools, const StreamCallback& callback,
        std::atomic<bool>* abort_flag = nullptr) override;
    void chat_stream_with_options(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools, const ChatRequestOptions& options,
        const StreamCallback& callback,
        std::atomic<bool>* abort_flag = nullptr) override;

protected:
    bool supports_prompt_cache_key() const override;
    bool supports_compaction_tool_choice_none() const override { return true; }
    // The one URL that signed-in account requests go to. It is the only place
    // the account token may be sent, and it gets the same request policy as
    // the ACEModel catalog address (session cache key, rate-limit handling).
    // Virtual so tests can point it at a local server.
    virtual bool is_account_endpoint(const std::string& url) const;

private:
    AccountTokenSource account_token_;
    // Credential for one attempt. Account requests fetch it per attempt: the
    // token lives 15 minutes and is replaced on every renewal, so a retry must
    // not reuse the one captured before the wait. Returns false with `failure`
    // filled when there is nothing to send.
    bool attempt_token(const std::string& url, const std::string& rejected,
        std::string& token, ProviderErrorInfo& failure) const;
    nlohmann::json responses_body(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools, bool stream, bool for_compaction,
        const ChatRequestOptions* options, std::string& error) const;
    ChatResponse chat_impl(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools, const std::atomic<bool>* abort_flag,
        bool for_compaction, const ChatRequestOptions* options);
    void stream_impl(const std::vector<ChatMessage>& messages,
        const std::vector<ToolDef>& tools, const StreamCallback& callback,
        std::atomic<bool>* abort_flag, const ChatRequestOptions* options);
};

} // namespace acecode
