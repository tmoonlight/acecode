#pragma once

#include "utils/joining_thread.hpp"

#include <string>

namespace acecode {

// 后台压缩存量轨迹文件(session/session_trajectory_compaction.hpp):旧版本
// 留下的 trajectory.jsonl 单个就能到几个 GB,升级后要自己收回来,不能指望用户
// 手动删。启动后先等一会儿,不跟冷启动抢磁盘;之后隔几个小时再扫一遍,收掉
// 当时正被使用、没能处理的会话。析构时停下并等线程结束。
class TrajectoryMaintenance {
public:
    explicit TrajectoryMaintenance(std::string data_dir);

private:
    JoiningThread worker_;
};

} // namespace acecode
