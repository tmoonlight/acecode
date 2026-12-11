#include "background_notice.hpp"

#include "background_tasks.hpp"

#include <ctime>
#include <string_view>

namespace acecode {

namespace {

constexpr std::string_view kCloseTag = "</background-task>";
// 比这更短的投递延迟只是正常的排队,不写进通知。
constexpr std::int64_t kNotableDelayMs = 5000;

std::int64_t time_field(const nlohmann::json& task, const char* key) {
    const auto it = task.find(key);
    return it != task.end() && it->is_number_integer() ? it->get<std::int64_t>() : 0;
}

} // namespace

std::string background_local_time_text(std::int64_t unix_ms) {
    const std::time_t seconds = static_cast<std::time_t>(unix_ms / 1000);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0) return {};
#else
    if (!localtime_r(&seconds, &local)) return {};
#endif
    char buffer[64];
    const std::size_t size = std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S %z", &local);
    return std::string(buffer, size);
}

void complete_background_notice(std::string& text, nlohmann::json& task,
                                const BackgroundDelivery& delivery) {
    if (!task.is_object()) return;
    std::string note;
    const std::int64_t notified_at = time_field(task, "notified_at_ms");
    const std::int64_t delay = delivery.delivered_at_ms - notified_at;
    if (notified_at > 0 && delay >= kNotableDelayMs) {
        note += "This notice was delivered at " + background_local_time_text(delivery.delivered_at_ms) +
                ", " + background_duration_text(delay) + " later.\n";
    }
    // 网状子代理被连带停止的通知没有开始时刻,但原因本身就说明是这次停止造成的。
    const std::int64_t started_at = time_field(task, "started_at_ms");
    const bool stopped_with_work = task.value("stop_reason", std::string{}) ==
                                   background_stop_reason(BackgroundStopCause::WorkStopped);
    if (delivery.stopped_at_ms > 0 &&
        (stopped_with_work || (started_at > 0 && delivery.stopped_at_ms >= started_at))) {
        note += std::string(delivery.stopped_by_user ? "The user stopped your work at "
                                                     : "Your work was stopped at ") +
                background_local_time_text(delivery.stopped_at_ms) +
                ", after this task had been started. This notice is for your information only: "
                "do not resume the stopped work unless a later message asks for it.\n";
    }
    if (delivery.recorded) {
        note += "You were not woken for this notice; it was only added to the conversation.\n";
        task["recorded"] = true;
    }
    if (note.empty()) return;
    if (text.size() >= kCloseTag.size() &&
        text.compare(text.size() - kCloseTag.size(), kCloseTag.size(), kCloseTag) == 0) {
        text.insert(text.size() - kCloseTag.size(), note);
    } else {
        if (!text.empty() && text.back() != '\n') text += '\n';
        text += note;
    }
}

} // namespace acecode
