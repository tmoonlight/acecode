#pragma once

// 敏感插件选项(userConfig 里 sensitive: true)的值存放处(openspec add-plugin-settings-actions D5)。
//
// Windows 用凭据管理器,macOS 用钥匙串;别的平台没有统一可用的系统凭据库(Linux 不一定装了
// libsecret,安卓没有),退回 <数据目录>/plugins/secrets.json,文件权限 0600。安装记录里只记
// 哪些键有值,不记值。条目名用安装记录顶层的随机 store_id 区分数据目录:数据目录迁移后照样找得到,
// 两个数据目录不会互相覆盖。
//
// 单测不碰真实凭据库:ScopedPluginSecretBackend 换成内存实现(临时 USERPROFILE 隔离不了
// Windows 凭据管理器)。

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace acecode::plugins {

class PluginSecretBackend {
public:
    virtual ~PluginSecretBackend() = default;
    // nullopt = 读失败;空串 = 没有这一项。
    virtual std::optional<std::string> read(const std::string& data_dir, const std::string& key) = 0;
    // 空值等同 erase。
    virtual bool write(const std::string& data_dir, const std::string& key, const std::string& value) = 0;
    virtual bool erase(const std::string& data_dir, const std::string& key) = 0;
};

// 一个敏感值最多多少字节(Windows 凭据的值最多 2560 字节)。
constexpr std::size_t kMaxSensitiveOptionBytes = 2048;

// 条目名:<store_id>/<插件名>/<选项键>。
std::string plugin_secret_key(const std::string& store_id,
                              const std::string& plugin,
                              const std::string& option);

// 当前进程用的实现(默认是本平台的系统凭据库或回退文件)。
std::shared_ptr<PluginSecretBackend> plugin_secret_backend();

std::shared_ptr<PluginSecretBackend> make_memory_plugin_secret_backend();

// 测试用:构造时换成给定实现(默认内存实现),析构时换回。
class ScopedPluginSecretBackend {
public:
    explicit ScopedPluginSecretBackend(std::shared_ptr<PluginSecretBackend> backend = nullptr);
    ~ScopedPluginSecretBackend();
    ScopedPluginSecretBackend(const ScopedPluginSecretBackend&) = delete;
    ScopedPluginSecretBackend& operator=(const ScopedPluginSecretBackend&) = delete;
    PluginSecretBackend& backend() { return *backend_; }

private:
    std::shared_ptr<PluginSecretBackend> backend_;
    std::shared_ptr<PluginSecretBackend> previous_;
};

} // namespace acecode::plugins
