// The control socket: protocol.h's messages, one JSON object per line, over a Unix socket only this user can open.
#pragma once

#include "ombra/json.h"

#include <functional>
#include <memory>
#include <string>

namespace ombra::lin {

class Server {
public:
    // `app` is kOverlay for Ombra's own window, which speaks the internal surface of protocol.h.
    static constexpr const char* kOverlay = "Ombra";
    using Handler = std::function<JsonValue(const std::string& type, const JsonValue& req, const std::string& app, bool overlay)>;
    // Null when the socket can't be made; `taken` says another engine has it.
    static std::unique_ptr<Server> Listen(const std::string& path, bool& taken);
    virtual ~Server() = default;  // lets another engine take the socket's place
    virtual void Close() = 0;     // ends every connection and waits for its thread

    virtual void Serve(Handler handler, std::function<void()> on_exit) = 0;  // returns at once
    virtual void Broadcast(const std::string& event, JsonValue fields) = 0;
};

// The other end, for the command line and the window.
class Client {
public:
    ~Client();
    enum class Opened { kOk, kNotRunning, kRefused };
    Opened Open(const std::string& path, const std::string& app);
    // Sends `req` and waits for its answer; events that come first are dropped. False: no answer.
    bool Ask(JsonValue req, JsonValue& answer, int timeout_ms);
    bool Read(JsonValue& message, int timeout_ms);  // the next line; -1: however long it takes
    int  Fd() const { return fd_; }

private:
    int         fd_ = -1;
    std::string buffer_;
    int         next_id_ = 1;
};

}  // namespace ombra::lin
