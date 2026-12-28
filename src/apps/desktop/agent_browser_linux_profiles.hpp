#pragma once

// 内嵌浏览器的 Cookie 存储 -> Chromium 的身份目录(profile),只有 Linux 用。
//
// Chromium 没有可靠的办法把一个正在用的身份清空(DevTools 协议的整体清除在新版本里被去掉
// 了),所以「清空」= 删掉旧目录,之后换一个新目录。目录名是「前缀-序号」,序号最大的就是
// 正在用的那个,不另外记文件。

#include "agent_browser_cookie_jars.hpp"

#include <filesystem>
#include <map>
#include <string>

namespace acecode::desktop {

class AgentBrowserLinuxProfiles {
public:
    explicit AgentBrowserLinuxProfiles(std::filesystem::path user_data_dir = {});

    // 这份存储用的目录名,没有就建。建不了时返回空串。
    std::string directory(const AgentBrowserCookieStoreKey& key);
    // 磁盘上有没有这份存储(没有就不必为了复制 Cookie 去打开它)。
    bool exists(const AgentBrowserCookieStoreKey& key) const;
    // 之后 directory() 给出全新的目录,旧目录当场删除。浏览器可能还在用旧目录:已经打开的文件
    // 不受影响,但它随后可能又按原路径建出一点东西,所以过几秒要再调一次 remove_stale()。
    void clear(const AgentBrowserCookieStoreKey& key);
    // 删掉已经清空过的存储又冒出来的旧目录。
    void remove_stale();
    // 删掉上次没删干净的旧目录,以及「退出时清除」的全部目录。启动和退出时调用。
    void remove_leftovers();

private:
    void remove(const std::filesystem::path& directory);

    std::filesystem::path root_;
    // 目录名前缀 -> 能沿用的最小序号。删掉的目录名不能在同一次运行里再用(浏览器还记着
    // 它),没删成的也不能。
    std::map<std::string, int> first_usable_;
};

} // namespace acecode::desktop
