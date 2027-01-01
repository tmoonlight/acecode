#include "video.hpp"
#include "platform/process/piped_process.hpp"
#include "platform/process/process_runner.hpp"
#include "platform/process/which.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace acecode::daemon {
namespace {
// "-progress pipe:1" writes name=value lines.
double progress_seconds(std::string& pending, double before) {
    for (size_t end; (end = pending.find('\n')) != std::string::npos; pending.erase(0,end + 1))
        if (pending.rfind("out_time_us=",0) == 0) before = std::max(before,std::atof(pending.c_str() + 12) / 1e6);
    return before;
}
} // namespace

std::vector<VideoMaker> video_makers() {
    std::vector<VideoMaker> makers;
#if defined(_WIN32) || defined(__APPLE__)
    makers.push_back({"system",probe_native,shrink_native});
#endif
    makers.push_back({"ffmpeg",probe_ffmpeg,shrink_ffmpeg});
    return makers;
}

std::optional<VideoFacts> read_ffmpeg_facts(const std::string& output) {
    VideoFacts facts;
    int hours = 0, minutes = 0;
    double seconds = 0;
    const auto length = output.find("Duration: ");
    if (length == std::string::npos ||
        std::sscanf(output.c_str() + length,"Duration: %d:%d:%lf",&hours,&minutes,&seconds) != 3) return std::nullopt;
    facts.seconds = hours * 3600 + minutes * 60 + seconds;
    auto video = output.find(" Video: ");
    if (video == std::string::npos) return std::nullopt;
    const auto line = output.substr(video,output.find('\n',video) - video);
    // ", 1920x1080 [SAR 1:1 DAR 16:9]," but also "(avc1 / 0x31637661)".
    for (auto at = line.find(", "); at != std::string::npos; at = line.find(", ",at + 1))
        if (std::sscanf(line.c_str() + at,", %dx%d",&facts.width,&facts.height) == 2 && facts.width > 0 && facts.height > 0) break;
    if (facts.width <= 0 || facts.height <= 0 || facts.seconds <= 0) return std::nullopt;
    // A phone held upright films lying down and says how to turn it.
    const auto stream = output.find("Stream #",video);
    const auto turn = output.find("rotation of ",video);
    if (turn != std::string::npos && (stream == std::string::npos || turn < stream)) {
        const auto degrees = std::abs(std::atof(output.c_str() + turn + 12));
        if (degrees > 45 && degrees < 135) std::swap(facts.width,facts.height);
    }
    return facts;
}

std::optional<VideoFacts> probe_ffmpeg(const std::string& path) {
    const auto program = platform::which("ffmpeg");
    if (!program) return std::nullopt;
    // Without an output it ends with an error, after telling what it found.
    HookProcessOptions options;
    options.timeout_ms = 15000;
    const auto run = run_hook_process({*program,{"-hide_banner","-nostdin","-i",path}},"","",options);
    return run.started && !run.timed_out ? read_ffmpeg_facts(run.stderr_text) : std::nullopt;
}

bool shrink_ffmpeg(const std::string& from, const std::string& to, const VideoShape& shape, VideoWork& work, std::string& error) {
    const auto program = platform::which("ffmpeg");
    const auto facts = probe_ffmpeg(from);
    if (!program || !facts) {
        error = "ffmpeg cannot read it";
        return false;
    }
    const auto bits = [](int value) { return std::to_string(value); };
    platform::SpawnOptions options;
    options.kill_process_tree = true;
    options.argv = {*program,"-hide_banner","-loglevel","error","-nostdin","-y","-i",from,"-map","0:v:0","-map","0:a:0?",
        "-vf","scale=" + bits(shape.width) + ":" + bits(shape.height) + ":flags=bicubic,setsar=1",
        "-c:v","h264","-preset","veryfast","-pix_fmt","yuv420p","-b:v",bits(shape.video_bits),
        "-maxrate",bits(shape.video_bits * 5 / 4),"-bufsize",bits(shape.video_bits * 2),"-g","60",
        "-c:a","aac","-b:a",bits(shape.audio_bits),"-ac","2","-movflags","+faststart","-progress","pipe:1","-f","mp4",to};
    platform::PipedProcess process;
    if (!process.start(options,&error)) return false;
    std::string pending;
    double at = 0;
    while (work.wanted()) {
        char buffer[4096];
        bool quiet = false;
        const auto count = process.read_stdout_for(buffer,sizeof buffer,200,&quiet);
        if (quiet) continue;
        if (count <= 0) break;
        pending.append(buffer,static_cast<size_t>(count));
        at = progress_seconds(pending,at);
        work.done = std::min(0.99,at / facts->seconds);
    }
    const bool finished = work.wanted() && process.wait_exit(10000) && process.exit_code() == 0;
    if (!finished && work.wanted()) error = "ffmpeg ended with " + std::to_string(process.exit_code());
    process.terminate();
    return finished;
}
} // namespace acecode::daemon
