// The Linux build's tests: the Win32 layer under the shared ring and MP4 writer, and the Linux code that needs no
// screen, sound or GPU. Writes only to a folder of its own under /tmp.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "linux/audio.h"
#include "linux/desktop.h"
#include "linux/encoder.h"
#include "linux/engine.h"
#include "linux/hotkeys.h"
#include "linux/platform.h"
#include "linux/server.h"
#include "ombra/clip_file.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace ombra;
using namespace ombra::lin;

static std::string g_root;

static std::vector<uint8_t> Picture(int width, int height, int shift) {
    std::vector<uint8_t> p(static_cast<size_t>(width * height * 4));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            uint8_t* at = &p[static_cast<size_t>((y * width + x) * 4)];
            at[0] = static_cast<uint8_t>(x + shift);
            at[1] = static_cast<uint8_t>(y);
            at[2] = static_cast<uint8_t>(x ^ y);
        }
    return p;
}

// Frames encoded by x264 into `ring`, one per tick from `start`, and the parameters of them.
static std::shared_ptr<SegmentParams> Fill(Ring& ring, int64_t start, int frames, int fps) {
    Settings s;
    s.framerate = fps;
    s.adapter   = "cpu";
    s.codec     = "h264";
    std::string error;
    const auto  e = Encoder::Open(s, 320, 180, &error);
    REQUIRE_MESSAGE(e, error);
    auto params = std::make_shared<SegmentParams>();
    params->codec_header = e->Header();
    params->codec  = e->Codec();
    params->width  = 320;
    params->height = 180;
    params->fps    = static_cast<uint32_t>(fps);
    ring.SetBaseSegmentParams(params);
    for (int i = 0; i < frames; ++i) {
        const auto  p = Picture(320, 180, i);
        const Frame f{p.data(), 320, 180, 320 * 4, PixelFormat::kBgrx, static_cast<uint64_t>(i + 1)};
        REQUIRE(e->Encode(f, static_cast<uint64_t>(i), [&](const uint8_t* data, size_t size, uint64_t tick, bool key) {
            ring.Append(data, size, start + static_cast<int64_t>(tick) * kSecond / fps, tick, key);
        }));
    }
    return params;
}

TEST_CASE("text survives the trip to wide and back, bytes that aren't UTF-8 included") {
    for (const std::string& s : {std::string("plain"), std::string("Rosé 简体 \U0001F600"), std::string("bad \xFF\xC3 end"), std::string("\xED\xA0\x80")})
        CHECK(NarrowUtf8(WideFromUtf8(s)) == s);
}

TEST_CASE("the file layer: exclusive writers, truncate, seek, delete") {
    const std::wstring path = WideFromUtf8(g_root + "/layer ü.bin");
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    CHECK(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr) == INVALID_HANDLE_VALUE);
    CHECK(GetLastError() == ERROR_SHARING_VIOLATION);
    DWORD wrote = 0;
    CHECK(WriteFile(h, "0123456789", 10, &wrote, nullptr));
    LARGE_INTEGER at;
    at.QuadPart = 4;
    CHECK(SetFilePointerEx(h, at, nullptr, FILE_BEGIN));
    CHECK(SetEndOfFile(h));
    LARGE_INTEGER size{};
    CHECK(GetFileSizeEx(h, &size));
    CHECK(size.QuadPart == 4);
    CHECK(CloseHandle(h));
    CHECK(DeleteFileW(path.c_str()));
    CHECK(CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr) == INVALID_HANDLE_VALUE);
    CHECK(GetLastError() == ERROR_FILE_NOT_FOUND);
}

TEST_CASE("the ring keeps the newest footage and gives its memory back, in RAM and in a file") {
    for (const bool file : {false, true}) {
        CAPTURE(file);
        Ring         ring;
        const size_t capacity = 8u << 20;
        if (file) REQUIRE(ring.Init(capacity, 1u << 20, WideFromUtf8(g_root + "/ring.dat")));
        else ring.Init(capacity, 1u << 20);
        std::vector<uint8_t> au(100'000);
        for (int i = 0; i < 400; ++i) {
            std::fill(au.begin(), au.end(), static_cast<uint8_t>(i));
            ring.Append(au.data(), au.size(), i, static_cast<uint64_t>(i), i % 10 == 0);
        }
        CHECK(ring.LiveBytes() <= capacity);
        {
            RingPin pin = ring.Pin(0);
            REQUIRE(!pin.empty());
            CHECK(pin.front().is_keyframe);
            CHECK(pin.back().qpc == 399);
            bool same = true;
            for (const AuDescriptor& d : pin) {
                std::vector<uint8_t> out;
                same &= pin.ReadInto(d, out) && out.size() == au.size() && out.front() == static_cast<uint8_t>(d.qpc) && out.back() == out.front();
            }
            CHECK(same);
        }
        CHECK(ring.Release());
        if (!file) CHECK(ring.CommittedBytes() == 0);
        ring.Append(au.data(), au.size(), 1000, 1000, true);
        CHECK(ring.Pin(0).size() == 1);
    }
}

TEST_CASE("a ring file that can't be made falls back to RAM") {
    Ring ring;
    CHECK_FALSE(ring.Init(4000, 1000, L"/proc/no/ring.dat"));
    CHECK(ring.TakeStorageLost());
}

TEST_CASE("encoded footage becomes an MP4 of the right length, trimmed on request") {
    Ring ring;
    ring.Init(32u << 20, 8u << 20);
    const auto params = Fill(ring, 0, 180, 60);
    RingPin    pin = ring.PinCovering(0);
    REQUIRE(pin.size() == 180);
    std::vector<MuxVideoSample> samples;
    for (const AuDescriptor& d : pin) samples.push_back({d.is_keyframe, d.index});
    const std::wstring path = WideFromUtf8(g_root + "/clip.mp4");
    REQUIRE(MuxWriteMp4(path, params->codec_header, 320, 180, 60, samples,
                        [&](size_t i, std::vector<uint8_t>& out) { return pin.ReadInto(pin[i], out); }, {}, params->codec));
    ClipInfo    info;
    std::string error;
    REQUIRE_MESSAGE(ReadClipInfo(path, info, &error), error);
    CHECK(info.duration_s == doctest::Approx(3.0).epsilon(0.001));
    CHECK(info.width == 320);
    const TrimResult t = TrimClip(path, WideFromUtf8(g_root + "/trim.mp4"), 2.0, 2.5);
    CHECK_MESSAGE(t.ok, t.error);
    CHECK(t.start_s == doctest::Approx(2.0));
}

TEST_CASE("a recording cut off by a crash is made playable") {
    Ring ring;
    ring.Init(32u << 20, 8u << 20);
    const auto        params = Fill(ring, 0, 300, 60);
    const std::string path = g_root + "/open.mp4";
    {
        Mp4FragmentedWriter w;
        REQUIRE(w.Open(WideFromUtf8(path), params->codec_header, 320, 180, 60, params->codec, {}, {}));
        RingPin              pin = ring.PinCovering(0);
        std::vector<uint8_t> bytes;
        for (const AuDescriptor& d : pin) {
            REQUIRE(pin.ReadInto(d, bytes));
            REQUIRE(w.AddVideo({d.is_keyframe, d.index}, bytes));
        }
        CHECK(Mp4FragmentedWriter::Recover(WideFromUtf8(path), {}).result == Mp4FragmentedWriter::Recovery::kInUse);
    }  // no Finish: as a crash leaves it
    const auto r = Mp4FragmentedWriter::Recover(WideFromUtf8(path), {});
    CHECK(r.result == Mp4FragmentedWriter::Recovery::kRecovered);
    CHECK(r.video_ms >= 3900);
    ClipInfo info;
    CHECK(ReadClipInfo(WideFromUtf8(path), info));
}

TEST_CASE("sound starts one frame early and skips to the picture's first moment") {
    std::vector<AuDescriptor> aus(5);
    for (int i = 0; i < 5; ++i) aus[static_cast<size_t>(i)].qpc = int64_t{i} * kFrameSamples * kSecond / kSampleRate;
    uint32_t skip = 0;
    CHECK(AudioStart(aus, aus[3].qpc + 100 * kSecond / kSampleRate + 1, skip) == 2);
    CHECK(skip >= kFrameSamples + 99);
    CHECK(skip <= kFrameSamples + 101);
    CHECK(AudioStart(aus, -1, skip) == -1);
}

TEST_CASE("sound that starts after the picture has silence before it") {
    Ring ring;
    ring.Init(1 << 20, 1 << 16);
    const int64_t        step = int64_t{kFrameSamples} * kSecond / kSampleRate;
    const std::vector<uint8_t> au(64, 7);
    for (int i = 0; i < 20; ++i) ring.Append(au.data(), au.size(), 10 * kSecond + i * step, static_cast<uint64_t>(i), true);
    MuxAudioTrack track;
    RingPin       pin = ring.Pin(9 * kSecond, 11 * kSecond);
    REQUIRE(TakeAudio(pin, 9 * kSecond, 10 * kSecond + 10 * step, track));
    // 48000 samples late: 47 frames of silence, 128 samples of them skipped, then the sound's own ten.
    CHECK(track.frames.size() == 57);
    CHECK(track.skip_samples == 128);
    CHECK(track.frames[47].data == au);
}

TEST_CASE("the output size keeps the shape and stays even") {
    int w = 0, h = 0;
    OutputSize("native", 1920, 1080, w, h);
    CHECK((w == 1920 && h == 1080));
    OutputSize("1080p", 3440, 1440, w, h);
    CHECK((w == 2580 && h == 1080));
    OutputSize("1440p", 1920, 1080, w, h);
    CHECK((w == 1920 && h == 1080));
    OutputSize("720p", 1080, 1920, w, h);
    CHECK((w == 720 && h == 1280));
    OutputSize("native", 1367, 769, w, h);
    CHECK((w == 1366 && h == 768));
}

static Settings Load(const std::string& json) {
    REQUIRE(WriteTextFile(GetPaths().config_file, json));
    return Derive(LoadSettings());
}

TEST_CASE("settings: the shared file, bad values, keys of others, Linux's own") {
    Settings s = Load(R"({"config_version":2,"buffer":{"seconds":90,"enabled":false},"capture":{"framerate":999,"monitors":["DP-3"],"backend":"portal"},"future":{"key":1}})");
    CHECK(s.buffer_seconds == 90);
    CHECK((s.framerate > 0 && s.framerate <= 240));
    CHECK(s.monitors == std::vector<std::string>{"DP-3"});
    CHECK(s.capture_backend == "portal");
    CHECK_FALSE(s.replay);
    CHECK(SaveReplay(true));
    CHECK(Derive(LoadSettings()).replay);
    const JsonValue root = ParseJson(ReadTextFile(GetPaths().config_file));
    CHECK(root.Find("future")->Find("key")->num == 1);
    CHECK(root.Find("capture")->Find("backend")->str == "portal");
}

TEST_CASE("settings: the first Linux version's file keeps its sound, notifications and shortcuts") {
    const Settings s = Load(R"({"capture":{"monitors":[]},"audio":{"desktop":true,"mic":false,"mic_device":"usb"},"output":{"root":"/srv/clips"},"notifications":{"enabled":false}})");
    REQUIRE(s.audio.size() == 2);
    CHECK((!s.audio[0].input && s.audio[0].enabled));
    CHECK((s.audio[1].input && !s.audio[1].enabled && s.audio[1].device == "usb"));
    CHECK(s.output_root == "/srv/clips");
    std::string why;
    CHECK_MESSAGE(ValidateRawConfigValue("audio.sources", LoadSettings().raw["audio.sources"], why), why);
    const Config c = LoadSettings().config;
    CHECK_FALSE(c.ui_toast_enabled);
    CHECK(c.hotkeys_toggle_record == "Alt+F9");
    CHECK(c.hotkeys_toggle_buffer.empty());
}

TEST_CASE("settings: the Windows default folder is the videos folder here") {
    CHECK(ExpandHome("%USERPROFILE%\\Videos\\Ombra") == GetPaths().videos_dir);
    CHECK(Load("{}").output_root.find('\\') == std::string::npos);
    CHECK(Load("{}").output_root.front() == '/');
}

TEST_CASE("shortcuts as Hyprland writes them") {
    CHECK(HyprlandKeys("Alt+F10") == "ALT + F10");
    CHECK(HyprlandKeys("Ctrl+Shift+S") == "CTRL + SHIFT + S");
    CHECK(HyprlandKeys("Alt+Num5") == "ALT + KP_5");
    CHECK(HyprlandKeys("").empty());
}

TEST_CASE("the game in front") {
    CHECK(GameFromHyprland(R"({"class":"steam_app_1172470","title":"Apex Legends","fullscreen":0})") == "Apex Legends");
    CHECK(GameFromHyprland(R"({"class":"FortniteClient-Win64-Shipping.exe","title":"Fortnite","fullscreen":2})") == "FortniteClient-Win64-Shipping");
    CHECK(GameFromHyprland(R"({"class":"firefox","title":"YouTube","fullscreen":2})").empty());
    CHECK(GameFromHyprland(R"({"class":"cs2","title":"Counter-Strike 2","fullscreen":2})") == "cs2");
    CHECK(GameFromHyprland(R"({"class":"cs2","title":"Counter-Strike 2","fullscreen":1})").empty());
    CHECK(GameFromHyprland("{}").empty());
    CHECK(GameFromHyprland("not json").empty());
}

TEST_CASE("file names") {
    CHECK(CleanFileName("a/b:c") == "a_b_c");
    CHECK(CleanFileName("..hidden. ") == "hidden");
    CHECK(CleanFileName(std::string(119, 'x') + "é") == std::string(119, 'x'));
    CHECK(CleanFileName("///").find('/') == std::string::npos);
}

// Says hello as ombra-ui of protocol `version` does, then asks for the status; what of the answers matters.
static std::string Overlay(const std::string& path, int version) {
    const int   fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof(a.sun_path), "%s", path.c_str());
    REQUIRE(::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0);
    const std::string ask = "{\"type\":\"hello\",\"v\":" + std::to_string(version) + "}\n{\"type\":\"status\"}\n";
    REQUIRE(::write(fd, ask.data(), ask.size()) == static_cast<ssize_t>(ask.size()));
    ::shutdown(fd, SHUT_WR);
    std::string all;
    char        buf[4096];
    for (ssize_t n; (n = ::read(fd, buf, sizeof(buf))) > 0;) all.append(buf, static_cast<size_t>(n));
    ::close(fd);
    for (const char* what : {R"("overlay":true)", "version_mismatch"})
        if (all.find(what) != std::string::npos) return what;
    return all;
}

TEST_CASE("the socket: hello first, answers by id, events, one engine") {
    const std::string path = g_root + "/t.sock";
    bool              taken = false;
    auto              server = Server::Listen(path, taken);
    REQUIRE(server);
    CHECK_FALSE(Server::Listen(path, taken));
    CHECK(taken);
    bool exited = false;
    server->Serve([](const std::string& type, const JsonValue&, const std::string& app, bool overlay) {
        JsonValue v = JsonValue::MakeObject();
        v.Set("ok", JsonValue::MakeBool(type == "status"));
        v.Set("who", JsonValue::MakeStr(app));
        v.Set("overlay", JsonValue::MakeBool(overlay));
        return v;
    }, [&] { exited = true; });
    Client c;
    REQUIRE(c.Open(path, "Test") == Client::Opened::kOk);
    JsonValue req = JsonValue::MakeObject(), answer;
    req.Set("type", JsonValue::MakeStr("status"));
    REQUIRE(c.Ask(req, answer, 2000));
    CHECK(answer.Find("who")->str == "Test");
    CHECK_FALSE(answer.Find("overlay")->b);
    // The overlay says its protocol instead of a name; one of another version is turned away.
    CHECK(Overlay(path, 2) == R"("overlay":true)");
    CHECK(Overlay(path, 1) == "version_mismatch");
    req.Set("type", JsonValue::MakeStr("subscribe"));
    REQUIRE(c.Ask(req, answer, 2000));
    server->Broadcast("clip_saved", JsonValue::MakeObject());
    REQUIRE(c.Read(answer, 2000));
    CHECK(answer.Find("event")->str == "clip_saved");
    Client nameless;
    CHECK(nameless.Open(path, "") == Client::Opened::kRefused);
    req.Set("type", JsonValue::MakeStr("exit"));
    CHECK(c.Ask(req, answer, 2000));
    server->Close();
    CHECK(exited);
    server.reset();
    CHECK(Server::Listen(path, taken));
}

int main(int argc, char** argv) {
    char dir[] = "/tmp/ombra-tests-XXXXXX";
    if (!::mkdtemp(dir)) return 1;
    g_root = dir;
    ::setenv("OMBRA_HOME", dir, 1);
    Log::SetEcho(false);
    const int result = doctest::Context(argc, argv).run();
    if (result == 0) fs::remove_all(g_root);
    else std::fprintf(stderr, "files kept in %s\n", dir);
    return result;
}
