#include "video.hpp"
#import <AVFoundation/AVFoundation.h>
#include <cmath>
#include <thread>

// AVFoundation reads what a Mac plays and writes with its own encoder.
namespace acecode::daemon {
namespace {
struct Opened {
    AVURLAsset* asset = nil;
    AVAssetTrack* video = nil;
    AVAssetTrack* audio = nil;
    VideoFacts facts;
};
std::optional<Opened> open(const std::string& path) {
    Opened out;
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    out.asset = [AVURLAsset URLAssetWithURL:url options:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    // Waits for the file. This runs on a thread of its own, which is what the
    // newer calls with a completion are for.
    out.video = [out.asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
    out.audio = [out.asset tracksWithMediaType:AVMediaTypeAudio].firstObject;
#pragma clang diagnostic pop
    if (!out.video) return std::nullopt;
    const CGSize shown = CGSizeApplyAffineTransform(out.video.naturalSize,out.video.preferredTransform);
    out.facts.width = static_cast<int>(std::lround(std::fabs(shown.width)));
    out.facts.height = static_cast<int>(std::lround(std::fabs(shown.height)));
    out.facts.seconds = CMTimeGetSeconds(out.asset.duration);
    if (!(out.facts.seconds > 0) || out.facts.width <= 0 || out.facts.height <= 0) return std::nullopt;
    return out;
}
std::string reason(NSError* error, const char* otherwise) {
    return error.localizedDescription ? std::string(error.localizedDescription.UTF8String) : otherwise;
}
// Moves what is ready from one side to the other. False once it is all over.
bool move(AVAssetReaderOutput* from, AVAssetWriterInput* to, double* at, bool& open_) {
    bool moved = false;
    while (open_ && to.readyForMoreMediaData) {
        CMSampleBufferRef sample = [from copyNextSampleBuffer];
        if (!sample) {
            [to markAsFinished];
            open_ = false;
            break;
        }
        if (at) *at = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample));
        const bool taken = [to appendSampleBuffer:sample];
        CFRelease(sample);
        if (!taken) { open_ = false; break; }
        moved = true;
    }
    return moved;
}
} // namespace

std::optional<VideoFacts> probe_native(const std::string& path) {
    @autoreleasepool {
        const auto file = open(path);
        return file ? std::optional(file->facts) : std::nullopt;
    }
}

bool shrink_native(const std::string& from, const std::string& to, const VideoShape& shape, VideoWork& work, std::string& error) {
    @autoreleasepool {
        const auto file = open(from);
        NSError* failure = nil;
        AVAssetReader* reader = file ? [AVAssetReader assetReaderWithAsset:file->asset error:&failure] : nil;
        NSURL* target = [NSURL fileURLWithPath:[NSString stringWithUTF8String:to.c_str()]];
        [NSFileManager.defaultManager removeItemAtURL:target error:nil];
        AVAssetWriter* writer = reader ? [AVAssetWriter assetWriterWithURL:target fileType:AVFileTypeMPEG4 error:&failure] : nil;
        if (!writer) {
            error = reason(failure,"cannot read it");
            return false;
        }
        writer.shouldOptimizeForNetworkUse = YES;
        // Written the way it was filmed, with the note how to turn it.
        const bool lying = std::lround(std::fabs(file->video.naturalSize.width)) != file->facts.width;
        const int width = lying ? shape.height : shape.width, height = lying ? shape.width : shape.height;
        AVAssetReaderTrackOutput* pictures = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:file->video
            outputSettings:@{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)}];
        pictures.alwaysCopiesSampleData = NO;
        [reader addOutput:pictures];
        AVAssetWriterInput* video = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:@{
            AVVideoCodecKey: AVVideoCodecTypeH264, AVVideoWidthKey: @(width), AVVideoHeightKey: @(height),
            AVVideoCompressionPropertiesKey: @{AVVideoAverageBitRateKey: @(shape.video_bits), AVVideoMaxKeyFrameIntervalDurationKey: @2,
                AVVideoProfileLevelKey: AVVideoProfileLevelH264MainAutoLevel}}];
        video.transform = file->video.preferredTransform;
        [writer addInput:video];
        AVAssetReaderAudioMixOutput* sounds = nil;
        AVAssetWriterInput* audio = nil;
        if (file->audio) {
            sounds = [AVAssetReaderAudioMixOutput assetReaderAudioMixOutputWithAudioTracks:@[file->audio]
                audioSettings:@{AVFormatIDKey: @(kAudioFormatLinearPCM), AVSampleRateKey: @44100, AVNumberOfChannelsKey: @2}];
            [reader addOutput:sounds];
            audio = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:@{
                AVFormatIDKey: @(kAudioFormatMPEG4AAC), AVSampleRateKey: @44100, AVNumberOfChannelsKey: @2, AVEncoderBitRateKey: @(shape.audio_bits)}];
            [writer addInput:audio];
        }
        if (![reader startReading] || ![writer startWriting]) {
            error = reason(reader.error ? reader.error : writer.error,"cannot start");
            return false;
        }
        [writer startSessionAtSourceTime:kCMTimeZero];
        bool seeing = true, hearing = audio != nil;
        double at = 0;
        while ((seeing || hearing) && work.wanted() && writer.status == AVAssetWriterStatusWriting) {
            @autoreleasepool {
                const bool seen = move(pictures,video,&at,seeing);
                const bool heard = audio && move(sounds,audio,nullptr,hearing);
                work.done = std::fmin(0.99,at / file->facts.seconds);
                if (!seen && !heard) std::this_thread::sleep_for(std::chrono::milliseconds(3));
            }
        }
        if (!work.wanted() || reader.status == AVAssetReaderStatusFailed || writer.status != AVAssetWriterStatusWriting) {
            if (work.wanted()) error = reason(reader.error ? reader.error : writer.error,"cannot read it to the end");
            [reader cancelReading];
            [writer cancelWriting];
            return false;
        }
        dispatch_semaphore_t finished = dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(finished); }];
        dispatch_semaphore_wait(finished,DISPATCH_TIME_FOREVER);
        if (writer.status == AVAssetWriterStatusCompleted) return true;
        error = reason(writer.error,"cannot finish");
        return false;
    }
}
} // namespace acecode::daemon
