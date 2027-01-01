#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Smaller versions of a video, for a phone whose way to this computer is slower
// than the picture plays. Windows and macOS use the encoder of the system. An
// installed ffmpeg serves Linux and whatever the system cannot read.
namespace acecode::daemon {
struct VideoFacts {
    double seconds = 0;
    int width = 0, height = 0; // As it is shown, turned upright.
};
struct VideoShape {
    int width = 0, height = 0;
    int video_bits = 0, audio_bits = 0; // Per second.
};
// Between whoever waits for a version and the thread that makes it.
class VideoWork {
public:
    void ask() { asked_ = ticks(); }
    void stop() { stopped_ = true; }
    // Nobody asked for a while: the phone is gone or plays something else.
    bool wanted() const { return !stopped_ && ticks() - asked_ < 20000; }
    std::atomic<double> done{0}; // 0 to 1.
private:
    static int64_t ticks() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    std::atomic<int64_t> asked_{ticks()};
    std::atomic<bool> stopped_{false};
};

struct VideoMaker {
    const char* name;
    // Nothing when this one cannot read the file, or is not there.
    std::optional<VideoFacts> (*probe)(const std::string& path);
    // Writes an MP4 with H.264 and AAC. False leaves a reason in error, which is
    // empty when the work was no longer wanted.
    bool (*shrink)(const std::string& from, const std::string& to, const VideoShape&, VideoWork&, std::string& error);
};
// Those of this system, the preferred one first.
std::vector<VideoMaker> video_makers();

std::optional<VideoFacts> probe_ffmpeg(const std::string& path);
bool shrink_ffmpeg(const std::string& from, const std::string& to, const VideoShape&, VideoWork&, std::string& error);
#if defined(_WIN32) || defined(__APPLE__)
std::optional<VideoFacts> probe_native(const std::string& path);
bool shrink_native(const std::string& from, const std::string& to, const VideoShape&, VideoWork&, std::string& error);
#endif
// What `ffmpeg -i` prints about a file.
std::optional<VideoFacts> read_ffmpeg_facts(const std::string& output);
} // namespace acecode::daemon
