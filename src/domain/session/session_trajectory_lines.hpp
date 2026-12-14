#pragma once

#include "session_file_reader.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace acecode {

// 逐行读一个轨迹文件,内存里只留当前这一行(旧格式的文件能到几个 GB)。
// 读的是打开那一刻的文件内容:之后追加的记录不在范围内。文件句柄不会被子进程
// 继承,也不妨碍别人替换这个文件(Windows 上普通文件流两样都做不到)。
class TrajectoryLineReader {
public:
    explicit TrajectoryLineReader(const std::string& path);

    bool valid() const { return file_.valid(); }
    std::uint64_t size() const { return file_.size(); }
    const std::string& identity() const { return file_.identity(); }
    const SessionFileReader& file() const { return file_; }

    // 读下一行,不含换行符。terminated 为假表示这是没写完整的最后一行。
    // 读完或出错返回 false;用 failed() 区分。
    bool next(std::string& line, bool* terminated);
    bool failed() const { return failed_; }

private:
    SessionFileReader file_;
    std::string block_;
    std::size_t cursor_ = 0;
    std::uint64_t offset_ = 0;
    bool failed_ = false;
};

} // namespace acecode
