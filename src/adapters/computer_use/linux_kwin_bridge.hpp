#pragma once

#ifdef __linux__
#include "linux_native.hpp"

#include <optional>
#include <string>
#include <vector>

namespace acecode::computer_use::linux_x11 {

struct KWinCaptureResult {
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;
};

class KWinBridge {
public:
    KWinBridge();
    ~KWinBridge();
    KWinBridge(const KWinBridge&) = delete;
    KWinBridge& operator=(const KWinBridge&) = delete;

    bool initialize();
    bool ok() const;
    void tick();
    void refresh();

    std::vector<WindowInfo> list_windows();
    std::optional<WindowInfo> find_window(Window id);
    std::optional<WindowInfo> active_window();
    void activate(const WindowInfo& window);

    KWinCaptureResult capture_window(const WindowInfo& window,
                                     const std::string& observation_id, std::size_t index);

    void mouse_move(int x, int y);
    void mouse_button(unsigned int linux_button, bool down);
    void mouse_axis(unsigned int axis, double value);
    void key_keysym(unsigned long keysym, bool down);
    void flush();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace acecode::computer_use::linux_x11
#endif
