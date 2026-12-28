// Sound, taken from PipeWire: everything the PC plays, single programs and microphones (audio.sources), mixed
// into tracks and kept as AAC in rings beside the video's.
#pragma once

#include "linux/settings.h"
#include "ombra/mux.h"
#include "ombra/ring.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ombra::lin {

constexpr int kSampleRate   = 48000;
constexpr int kFrameSamples = 1024;  // one AAC frame

class AudioTrack {
public:
    virtual ~AudioTrack() = default;
    virtual Ring&       Frames() = 0;             // one AAC frame per entry; its qpc is its first sample's time
    virtual int64_t     Through() const = 0;      // sound up to this time is in the ring
    virtual MuxAudioTrack Format() const = 0;     // name, rate, header; no frames
};

// Whose sound "game only" is: the process of the game's window and the window's class. Empty: no game.
struct GameProcess {
    int         pid = 0;
    std::string app;
    bool operator==(const GameProcess&) const = default;
};

class AudioCapture {
public:
    // Opens a track per group of sources that are on. A source that can't be opened is left out and logged.
    static std::unique_ptr<AudioCapture> Start(const Settings& settings);
    virtual ~AudioCapture() = default;
    virtual const std::vector<std::unique_ptr<AudioTrack>>& Tracks() const = 0;
    virtual void SetGame(const GameProcess& game) = 0;
    virtual void SetGain(const std::string& source, double gain_db) = 0;
    // Each source's id and state, as audio_status words them: live, quiet, waiting, no_game or off.
    virtual std::vector<std::pair<std::string, std::string>> States() const = 0;
};

struct AudioDevice {
    std::string id, name;  // the node's name, and what the user calls it
    bool        input = false, is_default = false;
};
std::vector<AudioDevice> ListAudioDevices();
struct AudioApp {
    int         pid = 0;
    std::string name, title;  // the program ("firefox", "Game.exe") and how it calls itself
};
std::vector<AudioApp> ListAudioApps();  // the programs with a sound open

// The frames that cover [from, until) of `pin`, into `track`: one more than needed ahead, which AAC wants
// decoded first, and skip_samples so that the file's sound starts exactly at `from`. Silence where they start later.
// False when there are none.
bool TakeAudio(RingPin& pin, int64_t from, int64_t until, MuxAudioTrack& track);
// How far before `from` a pin must reach for that.
constexpr int64_t kAudioLead = int64_t{3} * kFrameSamples * 1'000'000'000 / kSampleRate;
// Which frame of `aus` to start with, and the samples to skip from there to `from`; -1 when all are after `from`.
int AudioStart(const std::vector<AuDescriptor>& aus, int64_t from, uint32_t& skip_samples);

}  // namespace ombra::lin
