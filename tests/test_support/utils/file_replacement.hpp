#pragma once

#ifdef _WIN32

// 让存盘「换文件」的动作确定地落在规整路径的半路上,不靠撞时机。
//
// 规整路径时标准库先打开文件,再用 GetFinalPathNameByHandleW 问系统这个文件现在叫什么。这里接管测试程序导入表里的
// 这个函数:第一次问到盯着的文件时,先照 ReplaceFileW 的做法把它换掉,再照实回答。产品代码不需要为测试开口子。
// 单单占着一个改了名的旧文件复现不了:按原来的名字再打开,打开的已经是新文件。

#include "test_support/utils/concurrency_gate.hpp"

#include <windows.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

extern "C" {
extern decltype(&::GetFinalPathNameByHandleW) __imp_GetFinalPathNameByHandleW;
}

namespace acecode::test {

class ReplacedWhileResolving {
public:
    enum class Stage {
        InPlace, // 旧文件改名挪开了,新文件已经就位
        Gap,     // 旧文件挪开了,新文件还没就位
        Done,    // 整个替换做完,旧文件已经删掉
    };

    // 换上去的内容与原来相同。
    ReplacedWhileResolving(const std::filesystem::path& file, Stage stage)
        : file_(std::filesystem::canonical(file)), aside_(file_), stage_(stage) {
        aside_ += L"~RF20ae851.TMP";
        std::ifstream in(file_, std::ios::binary);
        content_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        current_ = this;
        original_ = __imp_GetFinalPathNameByHandleW;
        redirect(&answer);
    }
    ~ReplacedWhileResolving() {
        redirect(original_);
        current_ = nullptr;
    }
    ReplacedWhileResolving(const ReplacedWhileResolving&) = delete;
    ReplacedWhileResolving& operator=(const ReplacedWhileResolving&) = delete;

    // 换成了没有。为假说明没换成,或标准库改了查名字的做法,这个用例什么都没测到。
    bool happened(std::chrono::milliseconds timeout = std::chrono::seconds(0)) { return done_.wait(timeout); }
    const std::filesystem::path& aside() const { return aside_; }

private:
    using Query = decltype(&::GetFinalPathNameByHandleW);

    static void redirect(Query to) {
        DWORD protection = 0;
        ::VirtualProtect(&__imp_GetFinalPathNameByHandleW, sizeof(Query), PAGE_READWRITE, &protection);
        __imp_GetFinalPathNameByHandleW = to;
        ::VirtualProtect(&__imp_GetFinalPathNameByHandleW, sizeof(Query), protection, &protection);
    }

    static DWORD WINAPI answer(HANDLE handle, LPWSTR buffer, DWORD size, DWORD flags) {
        const DWORD length = original_(handle, buffer, size, flags);
        auto* const self = current_.load();
        if (!self || length == 0 || length >= size) return length;
        if (std::wstring(buffer, length) != L"\\\\?\\" + self->file_.native() || self->started_.exchange(true)) return length;
        if (self->replace()) self->done_.open();
        return original_(handle, buffer, size, flags);
    }

    bool replace() const {
        if (stage_ == Stage::Done) {
            auto next = file_;
            next += L".next";
            std::ofstream(next, std::ios::binary) << content_;
            return ::ReplaceFileW(file_.c_str(), next.c_str(), nullptr, 0, nullptr, nullptr) != FALSE;
        }
        if (!::MoveFileExW(file_.c_str(), aside_.c_str(), MOVEFILE_REPLACE_EXISTING)) return false;
        return stage_ == Stage::Gap || static_cast<bool>(std::ofstream(file_, std::ios::binary) << content_);
    }

    inline static std::atomic<ReplacedWhileResolving*> current_{nullptr};
    inline static Query original_ = nullptr;

    std::filesystem::path file_;
    std::filesystem::path aside_;
    Stage stage_;
    std::string content_;
    std::atomic<bool> started_{false};
    ConcurrencyGate done_;
};

} // namespace acecode::test

#endif
