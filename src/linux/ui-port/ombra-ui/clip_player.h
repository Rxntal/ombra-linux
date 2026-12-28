// Linux's stand-in for src/ombra-ui/clip_player.h, with the same interface: the Clips screen's preview,
// decoded with FFmpeg and heard through PipeWire (clip_player.cpp).
#pragma once

#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <memory>
#include <string>

inline const GUID MFVideoFormat_AV1{[](IUnknown*) -> void* { return nullptr; }}, MFVideoFormat_HEVC{[](IUnknown*) -> void* { return nullptr; }};

namespace ombra_ui {

class ClipPlayer {
public:
    ClipPlayer();
    ~ClipPlayer();
    ClipPlayer(const ClipPlayer&) = delete;
    ClipPlayer& operator=(const ClipPlayer&) = delete;

    enum class State { Empty, Loading, Ready, Failed };

    bool Init(ID3D11Device* device);
    bool Initialized() const { return initialized_; }
    void Open(const std::wstring& path);
    void Close();
    State GetState() const { return state_; }
    const std::wstring& Error() const { return error_; }
    void Play();
    void Pause();
    bool Playing() const;
    void Seek(double seconds);
    double Position() const;
    double Duration() const;
    void SetMuted(bool muted);
    bool Muted() const { return muted_; }
    void SetVolume(double volume);
    double Volume() const { return volume_; }
    void SetRate(double rate);
    double Rate() const { return rate_; }
    size_t AudioTrackCount() const;
    void SetAudioTrackEnabled(size_t index, bool enabled);
    void SetLoop(double start, double end);
    bool Tick(UINT max_w, UINT max_h);
    ID3D11Texture2D* Frame() const { return frame_.Get(); }
    uint64_t FrameGeneration() const { return frame_generation_; }
    UINT VideoWidth() const { return video_w_; }
    UINT VideoHeight() const { return video_h_; }
    static bool HasDecoder(const GUID& subtype);

private:
    struct Worker;
    std::unique_ptr<Worker> worker_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> frame_;
    bool         initialized_ = false, muted_ = false;
    State        state_ = State::Empty;
    std::wstring error_;
    UINT         video_w_ = 0, video_h_ = 0;
    uint64_t     frame_generation_ = 0;
    double       volume_ = 1.0, rate_ = 1.0;
};

}  // namespace ombra_ui
