#include "linux/server.h"

#include "linux/platform.h"
#include "ombra/log.h"
#include "ombra/protocol.h"
#include "ombra/util.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <list>
#include <mutex>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace ombra::lin {
namespace {

constexpr int         kApiVersion     = 1;
constexpr size_t      kMaxLine        = 1024 * 1024;
constexpr size_t      kMaxConnections = 32;
constexpr const char* kEvents[] = {"replay", "buffering", "game_start", "game_end", "clip_saved",
                                   "recording_started", "recording_stopped", "recording_recovered", "encoder", "exiting"};

bool Address(const std::string& path, sockaddr_un& a) {
    a = {};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof(a.sun_path)) return false;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}

bool SendLine(int fd, const JsonValue& v) {
    const std::string line = WriteJsonCompact(v) + "\n";
    for (size_t at = 0; at < line.size();) {
        const ssize_t n = ::send(fd, line.data() + at, line.size() - at, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += static_cast<size_t>(n);
    }
    return true;
}

// The next line of `fd` into `message`, through `buffer`. 1: got one, 0: closed, timed out or too long, -1: not JSON.
int ReadLine(int fd, std::string& buffer, JsonValue& message, int timeout_ms, size_t limit) {
    const int64_t deadline = QpcNow() + int64_t{timeout_ms} * 1'000'000;
    while (true) {
        if (const size_t nl = buffer.find('\n'); nl != std::string::npos) {
            const std::string text = buffer.substr(0, nl);
            buffer.erase(0, nl + 1);
            try {
                message = ParseJson(text);
                return message.type == JsonValue::Type::Object ? 1 : -1;
            } catch (const std::string&) {
                return -1;
            }
        }
        if (buffer.size() > limit) return 0;
        const int64_t left = timeout_ms < 0 ? -1 : std::max<int64_t>(0, (deadline - QpcNow()) / 1'000'000);
        pollfd p{fd, POLLIN, 0};
        const int ready = ::poll(&p, 1, static_cast<int>(left));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) return 0;
        char chunk[4096];
        const ssize_t n = ::read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        buffer.append(chunk, static_cast<size_t>(n));
    }
}

JsonValue Refusal(const char* error, const std::string& message) {
    JsonValue v = JsonValue::MakeObject();
    v.Set("ok", JsonValue::MakeBool(false));
    v.Set("error", JsonValue::MakeStr(error));
    v.Set("message", JsonValue::MakeStr(message));
    return v;
}

struct Connection {
    int                      fd = -1;
    std::mutex               write;   // answers and events, and events_
    std::vector<std::string> events;
    std::atomic<bool>        done{false};
    std::thread              thread;
};

class SocketServer final : public Server {
public:
    SocketServer(int fd, int lock, std::string path) : fd_(fd), lock_(lock), path_(std::move(path)) {}

    ~SocketServer() override {
        Close();
        ::close(lock_);
    }

    void Close() override {
        if (stop_.exchange(true)) return;
        ::shutdown(fd_, SHUT_RDWR);
        if (accept_.joinable()) accept_.join();
        ::unlink(path_.c_str());
        ::close(fd_);
        // SHUT_RD: a request being answered still gets its answer.
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (Connection& c : connections_) ::shutdown(c.fd, SHUT_RD);
        }
        for (Connection& c : connections_) c.thread.join();
        std::lock_guard<std::mutex> lock(mutex_);
        for (Connection& c : connections_) ::close(c.fd);
        connections_.clear();
    }

    void Serve(Handler handler, std::function<void()> on_exit) override {
        handler_ = std::move(handler);
        on_exit_ = std::move(on_exit);
        accept_  = std::thread([this] { Accept(); });
    }

    void Broadcast(const std::string& event, JsonValue fields) override {
        fields.Set("type", JsonValue::MakeStr("event"));
        fields.Set("event", JsonValue::MakeStr(event));
        std::lock_guard<std::mutex> lock(mutex_);
        for (Connection& c : connections_) {
            std::lock_guard<std::mutex> write(c.write);
            if (std::find(c.events.begin(), c.events.end(), event) == c.events.end()) continue;
            // Its socket timeout bounds this; one that doesn't read is let go.
            if (!SendLine(c.fd, fields)) ::shutdown(c.fd, SHUT_RDWR);
        }
    }

private:
    void Accept() {
        Log::SetThreadName("socket");
        while (!stop_) {
            const int fd = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) {
                if (stop_ || (errno != EINTR && errno != ECONNABORTED && errno != EMFILE)) break;
                if (errno == EMFILE) SleepUntil(QpcNow() + kSecond / 10);
                continue;
            }
            const timeval limit{1, 0};
            ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = connections_.begin(); it != connections_.end();) {
                if (!it->done) { ++it; continue; }
                it->thread.join();
                ::close(it->fd);
                it = connections_.erase(it);
            }
            if (connections_.size() >= kMaxConnections) {
                SendLine(fd, Refusal("too_many_connections", "too many programs are connected"));
                ::close(fd);
                continue;
            }
            Connection& c = connections_.emplace_back();
            c.fd     = fd;
            c.thread = std::thread([this, &c] {
                Talk(c);
                ::shutdown(c.fd, SHUT_RDWR);
                c.done = true;
            });
        }
    }

    void Talk(Connection& c) {
        Log::SetThreadName("client");
        std::string buffer, app;
        bool        overlay = false;
        const auto  answer = [&](JsonValue v, const std::string& type, const JsonValue* id) {
            JsonValue out = JsonValue::MakeObject();
            out.Set("type", JsonValue::MakeStr(type));
            if (id) out.Set("id", *id);
            for (auto& [key, value] : v.obj) out.Set(key, std::move(value));
            std::lock_guard<std::mutex> lock(c.write);
            return SendLine(c.fd, out);
        };
        while (true) {
            JsonValue req;
            const int got = ReadLine(c.fd, buffer, req, app.empty() ? 5000 : -1, kMaxLine);
            if (got == 0) return;
            const JsonValue* t = got > 0 ? req.Find("type") : nullptr;
            if (!t || t->type != JsonValue::Type::String) {
                answer(Refusal("bad_message", "not a JSON object with a \"type\""), "error", nullptr);
                return;
            }
            const std::string type = t->str;
            const JsonValue*  id   = req.Find("id");
            if (app.empty()) {
                const JsonValue* api  = req.Find("api");
                const JsonValue* name = req.Find("app");
                if (const JsonValue* v = req.Find("v"); type == "hello" && v && !api) {
                    if (v->num != kProtocolVersion) {
                        answer(Refusal("version_mismatch", "ombra-ui and ombra are of different versions: restart Ombra"), type, id);
                        return;
                    }
                    app     = kOverlay;
                    overlay = true;
                    JsonValue ok = JsonValue::MakeObject();
                    ok.Set("ok", JsonValue::MakeBool(true));
                    if (!answer(std::move(ok), type, id)) return;
                    continue;
                }
                if (type != "hello" || !name || name->type != JsonValue::Type::String || name->str.empty() || name->str.size() > 64) {
                    answer(Refusal("bad_request", "say hello first, with \"app\" a name of 1-64 bytes"), type, id);
                    return;
                }
                if (!api || api->num != kApiVersion) {
                    JsonValue v = Refusal("unsupported_version", "this engine speaks api 1");
                    v.Set("min", JsonValue::MakeNum(kApiVersion));
                    v.Set("max", JsonValue::MakeNum(kApiVersion));
                    answer(std::move(v), type, id);
                    return;
                }
                app = name->str;
                JsonValue v = JsonValue::MakeObject();
                v.Set("ok", JsonValue::MakeBool(true));
                v.Set("api", JsonValue::MakeNum(kApiVersion));
                v.Set("engine", JsonValue::MakeStr(OMBRA_LINUX_VERSION));
                if (!answer(std::move(v), type, id)) return;
                continue;
            }
            JsonValue v;
            if (type == "subscribe") v = Subscribe(c, req);
            else if (type == "exit" || type == "shutdown") (v = JsonValue::MakeObject()).Set("ok", JsonValue::MakeBool(true));
            else v = handler_(type, req, app, overlay);
            const bool sent = answer(std::move(v), type, id);
            if (type == "exit" || type == "shutdown") on_exit_();
            if (!sent) return;
        }
    }

    static JsonValue Subscribe(Connection& c, const JsonValue& req) {
        const JsonValue* wanted = req.Find("events");
        JsonValue        names = JsonValue::MakeArray();
        std::lock_guard<std::mutex> lock(c.write);
        c.events.clear();
        for (const char* event : kEvents) {
            const bool want = !wanted || std::any_of(wanted->arr.begin(), wanted->arr.end(),
                                                     [&](const JsonValue& w) { return w.str == event; });
            if (!want) continue;
            c.events.push_back(event);
            names.arr.push_back(JsonValue::MakeStr(event));
        }
        JsonValue v = JsonValue::MakeObject();
        v.Set("ok", JsonValue::MakeBool(true));
        v.Set("events", std::move(names));
        return v;
    }

    const int             fd_, lock_;
    const std::string     path_;
    Handler               handler_;
    std::function<void()> on_exit_;
    std::atomic<bool>     stop_{false};
    std::mutex            mutex_;
    std::list<Connection> connections_;
    std::thread           accept_;
};

}  // namespace

std::unique_ptr<Server> Server::Listen(const std::string& path, bool& taken) {
    taken = false;
    sockaddr_un a;
    if (!Address(path, a)) {
        Log::Error("the socket's path is too long: \u00AB%s\u00BB", path.c_str());
        return nullptr;
    }
    // The lock tells a running engine from a socket file a crash left behind.
    const int lock = ::open((path + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock < 0) {
        Log::Error("can't create \u00AB%s.lock\u00BB: %s", path.c_str(), std::strerror(errno));
        return nullptr;
    }
    // One that is closing gives it up within moments.
    bool ours = false;
    for (int i = 0; !(ours = ::flock(lock, LOCK_EX | LOCK_NB) == 0) && i < 50; ++i) {
        const int  one = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const bool open = ::connect(one, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
        ::close(one);
        if (open && i > 5) break;
        ::usleep(100 * 1000);
    }
    if (!ours) {
        taken = true;
        ::close(lock);
        return nullptr;
    }
    // Another program may still listen there (it holds no lock of ours): leave its socket alone.
    const int probe = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    taken = ::connect(probe, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
    ::close(probe);
    if (taken) {
        ::close(lock);
        return nullptr;
    }
    ::unlink(path.c_str());
    const int    fd  = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const mode_t old = ::umask(0177);
    const bool   ok  = ::bind(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0 && ::listen(fd, 16) == 0;
    ::umask(old);
    if (!ok) {
        Log::Error("can't listen on \u00AB%s\u00BB: %s", path.c_str(), std::strerror(errno));
        ::close(fd);
        ::close(lock);
        return nullptr;
    }
    return std::make_unique<SocketServer>(fd, lock, path);
}

Client::~Client() {
    if (fd_ >= 0) ::close(fd_);
}

Client::Opened Client::Open(const std::string& path, const std::string& app) {
    sockaddr_un a;
    if (!Address(path, a)) return Opened::kNotRunning;
    fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (::connect(fd_, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) return Opened::kNotRunning;
    JsonValue hello = JsonValue::MakeObject(), answer;
    hello.Set("type", JsonValue::MakeStr("hello"));
    hello.Set("api", JsonValue::MakeNum(kApiVersion));
    hello.Set("app", JsonValue::MakeStr(app));
    if (!Ask(std::move(hello), answer, 15000)) return Opened::kRefused;
    const JsonValue* ok = answer.Find("ok");
    return ok && ok->b ? Opened::kOk : Opened::kRefused;
}

bool Client::Read(JsonValue& message, int timeout_ms) {
    return ReadLine(fd_, buffer_, message, timeout_ms, 16u << 20) == 1;
}

bool Client::Ask(JsonValue req, JsonValue& answer, int timeout_ms) {
    const int id = next_id_++;
    req.Set("id", JsonValue::MakeNum(id));
    if (!SendLine(fd_, req)) return false;
    while (Read(answer, timeout_ms)) {
        const JsonValue* got = answer.Find("id");
        if (got && got->num == id) return true;
    }
    return false;
}

}  // namespace ombra::lin
