#ifdef _WIN32
#include "video.hpp"
#include "utils/encoding.hpp"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <stdexcept>

// Media Foundation, which every Windows but the N editions and the servers has.
// It is looked up when needed: linked, its absence would keep ACECode from starting.
namespace acecode::daemon {
namespace {
using Microsoft::WRL::ComPtr;

void check(HRESULT result, const char* what) {
    if (SUCCEEDED(result)) return;
    char text[96];
    std::snprintf(text,sizeof text,"%s 0x%08lx",what,static_cast<unsigned long>(result));
    throw std::runtime_error(text);
}

struct Library {
    HMODULE platform = ::LoadLibraryExW(L"mfplat.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE session = ::LoadLibraryExW(L"mf.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
};
#define ACE_MF(module, name) reinterpret_cast<decltype(&::name)>(reinterpret_cast<void*>(::GetProcAddress(library().module,#name)))
const Library& library() {
    static const Library loaded; // Stays for the life of the process, as the system does with it.
    return loaded;
}

// The thread of one job. Everything below is used on it alone.
class Foundation {
public:
    Foundation() {
        const auto start = ACE_MF(platform,MFStartup);
        if (!start || !library().session) throw std::runtime_error("no media support in this Windows");
        com_ = SUCCEEDED(::CoInitializeEx(nullptr,COINIT_MULTITHREADED));
        if (const auto result = start(MF_VERSION,MFSTARTUP_LITE); FAILED(result)) {
            if (com_) ::CoUninitialize();
            check(result,"MFStartup");
        }
    }
    ~Foundation() {
        ACE_MF(platform,MFShutdown)();
        if (com_) ::CoUninitialize();
    }
    Foundation(const Foundation&) = delete;
    Foundation& operator=(const Foundation&) = delete;
private:
    bool com_ = false;
};

struct Source {
    ComPtr<IMFMediaSource> media;
    VideoFacts facts;
    UINT32 rate_num = 30, rate_den = 1;
    explicit Source(const std::string& path) {
        ComPtr<IMFSourceResolver> resolver;
        check(ACE_MF(platform,MFCreateSourceResolver)(&resolver),"resolver");
        MF_OBJECT_TYPE kind = MF_OBJECT_INVALID;
        ComPtr<IUnknown> object;
        check(resolver->CreateObjectFromURL(utf8_to_wide(path).c_str(),
            MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE,nullptr,&kind,&object),"open");
        check(object.As(&media),"source");
        ComPtr<IMFPresentationDescriptor> content;
        check(media->CreatePresentationDescriptor(&content),"content");
        UINT64 length = 0;
        check(content->GetUINT64(MF_PD_DURATION,&length),"length");
        facts.seconds = static_cast<double>(length) / 1e7;
        DWORD count = 0;
        check(content->GetStreamDescriptorCount(&count),"streams");
        for (DWORD i = 0; i < count && !facts.width; ++i) {
            BOOL selected = FALSE;
            ComPtr<IMFStreamDescriptor> stream;
            ComPtr<IMFMediaTypeHandler> handler;
            ComPtr<IMFMediaType> type;
            GUID major{};
            if (FAILED(content->GetStreamDescriptorByIndex(i,&selected,&stream)) || FAILED(stream->GetMediaTypeHandler(&handler)) ||
                FAILED(handler->GetMajorType(&major)) || major != MFMediaType_Video || FAILED(handler->GetCurrentMediaType(&type))) continue;
            UINT32 width = 0, height = 0;
            if (FAILED(::MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&width,&height)) || !width || !height) continue;
            ::MFGetAttributeRatio(type.Get(),MF_MT_FRAME_RATE,&rate_num,&rate_den);
            // The session turns the picture upright itself.
            const auto turn = ::MFGetAttributeUINT32(type.Get(),MF_MT_VIDEO_ROTATION,0);
            if (turn == 90 || turn == 270) std::swap(width,height);
            facts.width = static_cast<int>(width);
            facts.height = static_cast<int>(height);
        }
        if (!facts.width || facts.seconds <= 0) throw std::runtime_error("no video in it");
        if (!rate_num || !rate_den || rate_num > rate_den * 30) { rate_num = 30; rate_den = 1; }
    }
    ~Source() { if (media) media->Shutdown(); }
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
};

ComPtr<IMFTranscodeProfile> profile(const Source& source, const VideoShape& shape) {
    ComPtr<IMFTranscodeProfile> out;
    check(ACE_MF(session,MFCreateTranscodeProfile)(&out),"profile");
    const auto attributes = [] {
        ComPtr<IMFAttributes> made;
        check(ACE_MF(platform,MFCreateAttributes)(&made,8),"attributes");
        return made;
    };
    const auto audio = attributes();
    audio->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
    audio->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);
    audio->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,44100);
    audio->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2);
    audio->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,1);
    audio->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,12000); // The least the encoder offers for stereo.
    check(out->SetAudioAttributes(audio.Get()),"audio");
    const auto video = attributes();
    video->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
    video->SetUINT32(MF_MT_AVG_BITRATE,static_cast<UINT32>(shape.video_bits));
    ::MFSetAttributeSize(video.Get(),MF_MT_FRAME_SIZE,static_cast<UINT32>(shape.width),static_cast<UINT32>(shape.height));
    ::MFSetAttributeRatio(video.Get(),MF_MT_FRAME_RATE,source.rate_num,source.rate_den);
    check(out->SetVideoAttributes(video.Get()),"video");
    const auto container = attributes();
    container->SetGUID(MF_TRANSCODE_CONTAINERTYPE,MFTranscodeContainerType_MPEG4);
    container->SetUINT32(MF_TRANSCODE_TOPOLOGYMODE,MF_TRANSCODE_TOPOLOGYMODE_HARDWARE_ALLOWED);
    check(out->SetContainerAttributes(container.Get()),"container");
    return out;
}

struct Session {
    ComPtr<IMFMediaSession> media;
    Session() { check(ACE_MF(session,MFCreateMediaSession)(nullptr,&media),"session"); }
    ~Session() { media->Shutdown(); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
};

void run(Session& session, const Source& source, VideoWork& work) {
    bool closing = false;
    ComPtr<IMFPresentationClock> clock;
    for (int late = 0;;) {
        ComPtr<IMFMediaEvent> event;
        const auto got = session.media->GetEvent(MF_EVENT_FLAG_NO_WAIT,&event);
        if (got == MF_E_NO_EVENTS_AVAILABLE) {
            if (!closing && !work.wanted()) {
                closing = true;
                session.media->Close();
            }
            if (closing && ++late > 200) return;
            MFTIME at = 0;
            if (clock && SUCCEEDED(clock->GetTime(&at)))
                work.done = std::clamp(static_cast<double>(at) / 1e7 / source.facts.seconds,0.0,0.99);
            ::Sleep(25);
            continue;
        }
        check(got,"event");
        MediaEventType type = MEUnknown;
        HRESULT status = S_OK;
        check(event->GetType(&type),"event");
        check(event->GetStatus(&status),"event");
        if (!closing) check(status,"transcode");
        if (type == MESessionTopologyStatus) {
            UINT32 state = 0;
            if (SUCCEEDED(event->GetUINT32(MF_EVENT_TOPOLOGY_STATUS,&state)) && state == MF_TOPOSTATUS_READY) {
                PROPVARIANT from;
                ::PropVariantInit(&from);
                check(session.media->Start(&GUID_NULL,&from),"start");
                ComPtr<IMFClock> any;
                if (SUCCEEDED(session.media->GetClock(&any))) any.As(&clock);
            }
        } else if (type == MESessionEnded) {
            closing = true;
            check(session.media->Close(),"close");
        } else if (type == MESessionClosed) return;
    }
}
} // namespace

std::optional<VideoFacts> probe_native(const std::string& path) {
    try {
        Foundation foundation;
        return Source(path).facts;
    } catch (const std::exception&) { return std::nullopt; }
}

bool shrink_native(const std::string& from, const std::string& to, const VideoShape& shape, VideoWork& work, std::string& error) {
    try {
        Foundation foundation;
        Source source(from);
        ComPtr<IMFTopology> topology;
        check(ACE_MF(session,MFCreateTranscodeTopology)(source.media.Get(),utf8_to_wide(to).c_str(),profile(source,shape).Get(),&topology),"topology");
        Session session;
        check(session.media->SetTopology(0,topology.Get()),"topology");
        run(session,source,work);
        return work.wanted();
    } catch (const std::exception& failure) {
        error = failure.what();
        return false;
    }
}
} // namespace acecode::daemon
#endif
