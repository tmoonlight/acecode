#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace acecode::web {

// 用户在 Word / Excel 预览里做过的修改,供撤销和重做(docs/documents.md)。只在内存里,按文件记。
// 记在后台而不是页面里:切页签、重载页面、面板拉出成独立窗口之后都还是同一份。
// AI 和 Office 改的不记。
class DocumentHistory {
public:
    static constexpr std::size_t kMaxSteps = 30;                // 每个文件
    static constexpr std::size_t kMaxBytes = 64 * 1024 * 1024;  // 所有文件合计

    struct Step {
        std::uint64_t id = 0;
        std::shared_ptr<const std::string> before;
        std::shared_ptr<const std::string> after;
        bool comments_only = false; // 只动了批注,页面不用重画正文
    };
    struct Available {
        bool undo = false;
        bool redo = false;
    };

    // 新的修改会清掉还没重做的那些。
    void record(const std::string& path, std::string before, std::string after, bool comments_only);
    // 下一次撤销(或重做)要退的是哪一步。
    std::optional<Step> next(const std::string& path, bool redo) const;
    // 这一步退(或重做)成功了。
    void moved(const std::string& path, std::uint64_t id, bool redo);
    Available available(const std::string& path) const;

private:
    struct File {
        std::vector<Step> steps;
        std::size_t done = 0;       // 前 done 步在文件里,后面的是撤销过的
        std::uint64_t used = 0;
    };
    void trim(const std::string& path);

    mutable std::mutex mutex_;
    std::map<std::string, File> files_;
    std::uint64_t counter_ = 0;
};

} // namespace acecode::web
