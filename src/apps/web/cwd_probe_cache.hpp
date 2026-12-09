#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace acecode::web {

struct CwdProbe {
    std::string hash;          // compute_cwd_hash(cwd);探测没回来时是不访问磁盘的那个值
    bool is_directory = false; // 探测没回来时按「不在」算
};

// 工作目录的两个事实(项目目录的 hash、目录还在不在)都要访问文件系统才知道。
// 目录在连不上的网络位置(断开的映射盘、关机的共享主机)时,一次访问会卡几十秒;
// 侧栏每 5 秒把每个项目、每个会话行都问一遍,不能让某一个残留的项目拖住全部。
//
// 规则:
//   - 结果缓存 kFreshFor;上次探测很慢的路径缓存 kSlowFreshFor。
//   - 没探测过、或上次很慢的路径,探测放到后台线程,调用方最多等 first_wait;
//     等不到就先用已有的旧结果,连旧结果都没有就按「目录不在」答复。后台探测
//     跑完后更新缓存。
//   - 一直很快的路径到期后在调用线程上重测,不另起线程。
class CwdProbeCache {
public:
    using Clock = std::chrono::steady_clock;
    using Prober = std::function<CwdProbe(const std::string& cwd)>;

    static constexpr std::chrono::milliseconds kFreshFor{5000};
    static constexpr std::chrono::milliseconds kSlowFreshFor{60000};
    static constexpr std::chrono::milliseconds kSlowThreshold{250};

    // prober 为空时用真实文件系统;测试注入假的。
    explicit CwdProbeCache(std::chrono::milliseconds first_wait = std::chrono::milliseconds(300),
                           Prober prober = {});

    CwdProbe probe(const std::string& cwd);
    std::string hash(const std::string& cwd) { return probe(cwd).hash; }
    bool is_directory(const std::string& cwd) { return probe(cwd).is_directory; }

private:
    struct Entry {
        CwdProbe result;
        bool known = false;   // result 可用(探测得到,或超时后的临时答复)
        bool slow = false;
        bool running = false; // 后台探测进行中
        std::uint64_t serial = 0; // 每完成一次探测加一
        Clock::time_point checked{};
    };
    struct State {
        std::mutex mu;
        std::condition_variable cv;
        std::map<std::string, Entry> entries; // 条目只增不删,引用在解锁期间保持有效
        Prober prober;
    };
    static void finish(State& state, const std::string& cwd, const CwdProbe& result,
                       Clock::duration cost);

    std::shared_ptr<State> state_;
    std::chrono::milliseconds first_wait_;
};

} // namespace acecode::web
