// Ombra's window on Linux: Home, Clips and Settings. It only talks to the engine over its socket and reads the
// clips folder; closing it leaves the engine recording.
#include "linux/frame.h"
#include "linux/platform.h"
#include "linux/server.h"
#include "linux/settings.h"
#include "linux/ui/picture.h"
#include "ombra/clip_file.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <adwaita.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace fs = std::filesystem;

namespace ombra::lin {
namespace {

constexpr const char* kAppId = "io.github.zyrecx.Ombra";

const char kCss[] =
    ".ombra-state { font-size: 28px; font-weight: 800; }"
    ".ombra-clip { padding: 0; }"
    ".ombra-clip picture { border-radius: 12px 12px 0 0; background: black; }"
    ".ombra-length { background: rgba(0,0,0,.72); color: white; border-radius: 6px; padding: 1px 7px; font-size: 12px; font-weight: 600; }"
    ".ombra-action { padding: 14px 26px; font-weight: 700; }";

// ---- work off the main thread ---------------------------------------------------------------------

// Runs `work` on GLib's thread pool, then `done` on the main thread with its result.
template <class T>
void Async(std::function<T()> work, std::function<void(T)> done) {
    struct Job { std::function<T()> work; std::function<void(T)> done; std::optional<T> result; };
    GTask* task = g_task_new(nullptr, nullptr, [](GObject*, GAsyncResult* r, gpointer) {
        auto* job = static_cast<Job*>(g_task_get_task_data(G_TASK(r)));
        if (job->result) job->done(std::move(*job->result));
    }, nullptr);
    g_task_set_task_data(task, new Job{std::move(work), std::move(done), {}}, [](gpointer p) { delete static_cast<Job*>(p); });
    g_task_run_in_thread(task, [](GTask* t, gpointer, gpointer data, GCancellable*) {
        auto* job = static_cast<Job*>(data);
        job->result = job->work();
        g_task_return_boolean(t, TRUE);
    });
    g_object_unref(task);
}

JsonValue Request(const char* type) {
    JsonValue v = JsonValue::MakeObject();
    v.Set("type", JsonValue::MakeStr(type));
    return v;
}
// The engine's answer; one with "error" "not_running" when there is no engine.
JsonValue AskEngine(JsonValue req, int timeout_ms = 15000) {
    Client    client;
    JsonValue answer;
    if (client.Open(GetPaths().socket, "Ombra") == Client::Opened::kOk && client.Ask(std::move(req), answer, timeout_ms)) return answer;
    answer = JsonValue::MakeObject();
    answer.Set("ok", JsonValue::MakeBool(false));
    answer.Set("error", JsonValue::MakeStr("not_running"));
    answer.Set("message", JsonValue::MakeStr("Ombra isn't running"));
    return answer;
}
bool Flag(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Bool && f->b;
}
double Num(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Number ? f->num : 0;
}
std::string Str(const JsonValue& v, const char* key) {
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::String ? f->str : std::string();
}
const std::vector<JsonValue>& List(const JsonValue& v, const char* key) {
    static const std::vector<JsonValue> kNone;
    const JsonValue* f = v.Find(key);
    return f && f->type == JsonValue::Type::Array ? f->arr : kNone;
}

std::string Length(double seconds) {
    const int s = static_cast<int>(std::lround(seconds));
    char      text[32];
    if (s >= 3600) std::snprintf(text, sizeof(text), "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(text, sizeof(text), "%d:%02d", s / 60, s % 60);
    return text;
}

// g_signal_connect with a std::function, freed with the object.
void On(gpointer object, const char* signal, std::function<void()> f) {
    g_signal_connect_data(object, signal, G_CALLBACK(+[](gpointer, gpointer data) { (*static_cast<std::function<void()>*>(data))(); }),
                          new std::function<void()>(std::move(f)),
                          [](gpointer data, GClosure*) { delete static_cast<std::function<void()>*>(data); }, G_CONNECT_DEFAULT);
}
// The same for "notify::..." signals, whose handlers get the property too.
void OnNotify(gpointer object, const char* signal, std::function<void()> f) {
    g_signal_connect_data(object, signal,
                          G_CALLBACK(+[](gpointer, GParamSpec*, gpointer data) { (*static_cast<std::function<void()>*>(data))(); }),
                          new std::function<void()>(std::move(f)),
                          [](gpointer data, GClosure*) { delete static_cast<std::function<void()>*>(data); }, G_CONNECT_DEFAULT);
}

// ---- the clips ------------------------------------------------------------------------------------

struct Clip {
    std::string path, name, game;
    double      seconds = 0;
    uint64_t    bytes = 0;
    time_t      when = 0;
};

std::vector<Clip> ReadClips(const std::string& root) {
    std::vector<Clip> clips;
    std::error_code   ec;
    const auto add = [&](const fs::path& p, const std::string& game) {
        if (p.extension() != ".mp4") return;
        Clip        c;
        struct stat st{};
        ClipInfo    info;
        // One still being recorded has no sample table yet and is left out.
        if (::stat(p.c_str(), &st) != 0 || !ReadClipInfo(WideFromUtf8(p.string()), info)) return;
        c.path    = p.string();
        c.name    = p.stem().string();
        c.game    = game;
        c.bytes   = static_cast<uint64_t>(st.st_size);
        c.when    = st.st_mtime;
        c.seconds = info.duration_s;
        clips.push_back(std::move(c));
    };
    for (const auto& e : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
        if (e.is_directory(ec)) {
            std::error_code inner;
            for (const auto& f : fs::directory_iterator(e.path(), fs::directory_options::skip_permission_denied, inner))
                add(f.path(), e.path().filename().string());
        } else {
            add(e.path(), "");
        }
    }
    std::sort(clips.begin(), clips.end(), [](const Clip& a, const Clip& b) { return a.when > b.when; });
    return clips;
}

// ---- the window -----------------------------------------------------------------------------------

class Window {
public:
    explicit Window(GtkApplication* app) {
        window_ = ADW_APPLICATION_WINDOW(adw_application_window_new(app));
        gtk_window_set_title(GTK_WINDOW(window_), "Ombra");
        gtk_window_set_default_size(GTK_WINDOW(window_), 980, 680);
        gtk_window_set_icon_name(GTK_WINDOW(window_), kAppId);

        stack_ = ADW_VIEW_STACK(adw_view_stack_new());
        adw_view_stack_add_titled_with_icon(stack_, BuildHome(), "home", "Home", "go-home-symbolic");
        adw_view_stack_add_titled_with_icon(stack_, BuildClips(), "clips", "Clips", "video-x-generic-symbolic");
        settings_page_ = adw_bin_new();
        adw_view_stack_add_titled_with_icon(stack_, settings_page_, "settings", "Settings", "emblem-system-symbolic");
        OnNotify(stack_, "notify::visible-child", [this] {
            const std::string page = adw_view_stack_get_visible_child_name(stack_);
            if (page == "clips") LoadClips();
            if (page == "settings") LoadSettingsPage();
        });

        GtkWidget* header   = adw_header_bar_new();
        GtkWidget* switcher = adw_view_switcher_new();
        adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(switcher), stack_);
        adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
        adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), switcher);
        GtkWidget* view = adw_toolbar_view_new();
        adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
        toasts_ = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
        adw_toast_overlay_set_child(toasts_, GTK_WIDGET(stack_));
        adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), GTK_WIDGET(toasts_));
        adw_application_window_set_content(window_, view);

        // Escape closes, as the overlay's does.
        GtkEventController* keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType, gpointer w) -> gboolean {
            if (key != GDK_KEY_Escape) return FALSE;
            gtk_window_close(GTK_WINDOW(w));
            return TRUE;
        }), window_);
        gtk_widget_add_controller(GTK_WIDGET(window_), keys);

        Poll();
        timer_ = g_timeout_add(1000, +[](gpointer self) -> gboolean {
            static_cast<Window*>(self)->Poll();
            return G_SOURCE_CONTINUE;
        }, this);
        gtk_window_present(GTK_WINDOW(window_));
    }

    void ShowPage(const char* page) { adw_view_stack_set_visible_child_name(stack_, page); }
    GtkWindow* Get() const { return GTK_WINDOW(window_); }

private:
    void Toast(const std::string& text) {
        AdwToast* t = adw_toast_new("");
        adw_toast_set_use_markup(t, FALSE);
        adw_toast_set_title(t, text.c_str());
        adw_toast_set_timeout(t, 4);
        adw_toast_overlay_add_toast(toasts_, t);
    }

    // ---- Home

    static GtkWidget* Action(const char* icon, const char* text, const char* style) {
        GtkWidget* b = gtk_button_new();
        GtkWidget* c = adw_button_content_new();
        adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(c), icon);
        adw_button_content_set_label(ADW_BUTTON_CONTENT(c), text);
        gtk_button_set_child(GTK_BUTTON(b), c);
        gtk_widget_add_css_class(b, "pill");
        gtk_widget_add_css_class(b, "ombra-action");
        if (style) gtk_widget_add_css_class(b, style);
        return b;
    }

    GtkWidget* BuildHome() {
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 22);
        gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
        for (auto set : {gtk_widget_set_margin_top, gtk_widget_set_margin_bottom, gtk_widget_set_margin_start, gtk_widget_set_margin_end}) set(box, 24);

        state_ = GTK_LABEL(gtk_label_new(""));
        gtk_widget_add_css_class(GTK_WIDGET(state_), "ombra-state");
        detail_ = GTK_LABEL(gtk_label_new(""));
        gtk_label_set_wrap(detail_, TRUE);
        gtk_label_set_justify(detail_, GTK_JUSTIFY_CENTER);
        gtk_widget_add_css_class(GTK_WIDGET(detail_), "dim-label");
        gtk_box_append(GTK_BOX(box), GTK_WIDGET(state_));
        gtk_box_append(GTK_BOX(box), GTK_WIDGET(detail_));

        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_widget_set_halign(row, GTK_ALIGN_CENTER);
        start_ = Action("media-playback-start-symbolic", "Start Ombra", "suggested-action");
        On(start_, "clicked", [this] { StartEngine(); });
        save_ = Action("document-save-symbolic", "Save clip", "suggested-action");
        On(save_, "clicked", [this] { SaveClip(); });
        record_ = Action("media-record-symbolic", "Record", nullptr);
        On(record_, "clicked", [this] { ToggleRecord(); });
        for (GtkWidget* b : {start_, save_, record_}) gtk_box_append(GTK_BOX(row), b);
        gtk_box_append(GTK_BOX(box), row);

        GtkWidget* group = adw_preferences_group_new();
        replay_ = adw_switch_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(replay_), "Instant Replay");
        adw_action_row_set_subtitle(ADW_ACTION_ROW(replay_), "Keep the last moments ready to save");
        OnNotify(replay_, "notify::active", [this] {
            if (updating_) return;
            JsonValue req = Request("replay");
            req.Set("replay", JsonValue::MakeBool(adw_switch_row_get_active(ADW_SWITCH_ROW(replay_))));
            Send(std::move(req), 15000, [](const JsonValue&) {});
        });
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), replay_);
        screens_ = adw_action_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(screens_), "Screen");
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), screens_);
        sound_ = adw_action_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(sound_), "Sound");
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), sound_);
        gtk_box_append(GTK_BOX(box), group);

        GtkWidget* clamp = adw_clamp_new();
        adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 620);
        adw_clamp_set_child(ADW_CLAMP(clamp), box);
        return clamp;
    }

    // Asks the engine and hands a success to `done`; a failure is a toast.
    void Send(JsonValue req, int timeout_ms, std::function<void(const JsonValue&)> done) {
        Async<JsonValue>([req = std::move(req), timeout_ms] { return AskEngine(req, timeout_ms); }, [this, done = std::move(done)](JsonValue answer) {
            if (Flag(answer, "ok")) done(answer);
            else Toast(Str(answer, "message"));
            Poll();
        });
    }

    void SaveClip() {
        gtk_widget_set_sensitive(save_, FALSE);
        JsonValue req = Request("clip");
        req.Set("wait", JsonValue::MakeBool(true));
        Async<JsonValue>([req] { return AskEngine(req, 120000); }, [this](JsonValue a) {
            gtk_widget_set_sensitive(save_, TRUE);
            Toast(Flag(a, "ok") ? "Clip saved: " + fs::path(Str(a, "path")).filename().string() : Str(a, "message"));
        });
    }

    void ToggleRecord() {
        const bool stop = recording_;
        gtk_widget_set_sensitive(record_, FALSE);
        Async<JsonValue>([stop] { return AskEngine(Request(stop ? "record_stop" : "record_start"), 300000); }, [this, stop](JsonValue a) {
            gtk_widget_set_sensitive(record_, TRUE);
            if (!Flag(a, "ok")) Toast(Str(a, "message"));
            else if (stop && !List(a, "paths").empty()) Toast("Recording saved: " + fs::path(List(a, "paths")[0].str).filename().string());
            Poll();
        });
    }

    void StartEngine() {
        gtk_widget_set_sensitive(start_, FALSE);
        // The `ombra` beside this program, else the one on PATH.
        char* self = g_file_read_link("/proc/self/exe", nullptr);
        std::string engine = self ? (fs::path(self).parent_path() / "ombra").string() : "ombra";
        g_free(self);
        if (!fs::exists(engine)) engine = "ombra";
        Async<int>([engine] {
            const char* argv[] = {engine.c_str(), "start", nullptr};
            int status = -1;
            if (!g_spawn_sync(nullptr, const_cast<char**>(argv), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr, &status, nullptr)) return -1;
            return status;
        }, [this](int status) {
            gtk_widget_set_sensitive(start_, TRUE);
            if (status != 0) Toast("Ombra couldn't start; see " + GetPaths().state_dir + "/ombra.log");
            Poll();
        });
    }

    void Poll() {
        if (polling_) return;
        polling_ = true;
        Async<JsonValue>([] { return AskEngine(Request("status"), 5000); }, [this](JsonValue s) {
            polling_ = false;
            ShowStatus(s);
        });
    }

    void ShowStatus(const JsonValue& s) {
        updating_ = true;
        const bool up = Flag(s, "ok"), replay = Flag(s, "replay"), buffering = Flag(s, "buffering");
        const auto& recordings = List(s, "recordings");
        recording_ = !recordings.empty();
        std::string problem, screens;
        double      held = 0;
        for (const JsonValue& o : List(s, "screens")) {
            if (const std::string p = Str(o, "problem"); !p.empty()) problem = Str(o, "monitor") + ": " + p;
            held = std::max(held, Num(o, "held_seconds"));
            char line[256];
            std::snprintf(line, sizeof(line), "%s · %.0f×%.0f at %.0f fps · %s · %.0f MB held", Str(o, "monitor").c_str(), Num(o, "width"),
                          Num(o, "height"), Num(o, "fps"), Str(o, "encoder").c_str(), Num(o, "held_mb"));
            if (Flag(o, "running")) screens += (screens.empty() ? "" : "\n") + std::string(line);
        }
        std::string state, detail;
        if (!up) {
            state  = "Ombra isn't running";
            detail = "Start it to keep the last moments of your screen and sound.";
        } else if (recording_) {
            state  = "Recording " + Length(Num(recordings[0], "seconds"));
            detail = "Instant Replay keeps running beside it.";
            if (!replay) detail = "Everything goes straight to the file.";
        } else if (!problem.empty()) {
            state  = "Can't see the screen";
            detail = problem;
        } else if (!replay) {
            state  = "Instant Replay is off";
            detail = "Nothing is being recorded.";
        } else if (buffering) {
            state  = "Ready";
            detail = "The last " + Length(std::min(held, Num(s, "buffer_seconds"))) + " can be saved" +
                     (Str(s, "game").empty() ? "." : " · " + Str(s, "game"));
        } else {
            state = "Starting…";
        }
        gtk_label_set_text(state_, state.c_str());
        gtk_label_set_text(detail_, detail.c_str());
        gtk_widget_set_visible(start_, !up);
        gtk_widget_set_visible(save_, up && replay);
        gtk_widget_set_visible(record_, up);
        adw_button_content_set_label(ADW_BUTTON_CONTENT(gtk_button_get_child(GTK_BUTTON(record_))), recording_ ? "Stop recording" : "Record");
        adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(gtk_button_get_child(GTK_BUTTON(record_))),
                                         recording_ ? "media-playback-stop-symbolic" : "media-record-symbolic");
        if (recording_) gtk_widget_add_css_class(record_, "destructive-action");
        else gtk_widget_remove_css_class(record_, "destructive-action");
        gtk_widget_set_sensitive(replay_, up);
        adw_switch_row_set_active(ADW_SWITCH_ROW(replay_), up && replay);
        gtk_widget_set_visible(screens_, !screens.empty());
        adw_action_row_set_subtitle(ADW_ACTION_ROW(screens_), screens.c_str());
        std::string sound;
        for (const JsonValue& t : List(s, "audio_tracks")) sound += (sound.empty() ? "" : " and ") + t.str;
        gtk_widget_set_visible(sound_, up && buffering);
        adw_action_row_set_subtitle(ADW_ACTION_ROW(sound_), sound.empty() ? "Off" : (sound + ", each on its own track").c_str());
        updating_ = false;
    }

    // ---- Clips

    GtkWidget* BuildClips() {
        clip_grid_ = gtk_flow_box_new();
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(clip_grid_), GTK_SELECTION_NONE);
        gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(clip_grid_), TRUE);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(clip_grid_), 5);
        gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(clip_grid_), 1);
        gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(clip_grid_), 14);
        gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(clip_grid_), 14);
        gtk_widget_set_valign(clip_grid_, GTK_ALIGN_START);
        for (auto set : {gtk_widget_set_margin_top, gtk_widget_set_margin_bottom, gtk_widget_set_margin_start, gtk_widget_set_margin_end}) set(clip_grid_, 18);
        GtkWidget* scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), clip_grid_);

        GtkWidget* none = adw_status_page_new();
        adw_status_page_set_icon_name(ADW_STATUS_PAGE(none), "video-x-generic-symbolic");
        adw_status_page_set_title(ADW_STATUS_PAGE(none), "No clips yet");
        adw_status_page_set_description(ADW_STATUS_PAGE(none), "Saved clips and recordings appear here.");
        clip_stack_ = GTK_STACK(gtk_stack_new());
        gtk_stack_add_named(clip_stack_, none, "none");
        gtk_stack_add_named(clip_stack_, scroll, "grid");
        return GTK_WIDGET(clip_stack_);
    }

    void LoadClips() {
        const unsigned load = ++clip_load_;
        Async<std::vector<Clip>>([] { return ReadClips(LoadSettings().output_root); }, [this, load](std::vector<Clip> clips) {
            if (load != clip_load_) return;
            gtk_flow_box_remove_all(GTK_FLOW_BOX(clip_grid_));
            for (const Clip& c : clips) gtk_flow_box_append(GTK_FLOW_BOX(clip_grid_), BuildClip(c));
            gtk_stack_set_visible_child_name(clip_stack_, clips.empty() ? "none" : "grid");
        });
    }

    GtkWidget* BuildClip(const Clip& c) {
        GtkWidget* picture = gtk_picture_new();
        gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
        gtk_widget_set_size_request(picture, 260, 146);
        g_object_ref(picture);
        Async<GdkTexture*>([path = c.path, at = c.seconds / 2] { return ReadPicture(path, at, 360, false); }, [picture](GdkTexture* t) {
            gtk_picture_set_paintable(GTK_PICTURE(picture), GDK_PAINTABLE(t));
            if (t) g_object_unref(t);
            g_object_unref(picture);
        });
        GtkWidget* overlay = gtk_overlay_new();
        gtk_overlay_set_child(GTK_OVERLAY(overlay), picture);
        GtkWidget* length = gtk_label_new(Length(c.seconds).c_str());
        gtk_widget_add_css_class(length, "ombra-length");
        gtk_widget_set_halign(length, GTK_ALIGN_END);
        gtk_widget_set_valign(length, GTK_ALIGN_END);
        gtk_widget_set_margin_end(length, 8);
        gtk_widget_set_margin_bottom(length, 8);
        gtk_overlay_add_overlay(GTK_OVERLAY(overlay), length);

        GtkWidget* play = gtk_button_new();
        gtk_button_set_child(GTK_BUTTON(play), overlay);
        gtk_button_set_has_frame(GTK_BUTTON(play), FALSE);
        gtk_widget_add_css_class(play, "ombra-clip");
        gtk_widget_set_tooltip_text(play, "Play");
        On(play, "clicked", [this, path = c.path] { Launch(path, false); });

        GtkWidget* title = gtk_label_new(c.name.c_str());
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_xalign(GTK_LABEL(title), 0);
        gtk_label_set_max_width_chars(GTK_LABEL(title), 1);
        gtk_widget_set_hexpand(title, TRUE);
        gtk_widget_set_tooltip_text(title, c.path.c_str());
        char size[32];
        std::snprintf(size, sizeof(size), "%.0f MB", static_cast<double>(c.bytes) / 1e6);
        GtkWidget* under = gtk_label_new(((c.game.empty() ? "" : c.game + " · ") + size).c_str());
        gtk_label_set_xalign(GTK_LABEL(under), 0);
        gtk_label_set_ellipsize(GTK_LABEL(under), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(under, "dim-label");
        gtk_widget_add_css_class(under, "caption");
        GtkWidget* text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_widget_set_hexpand(text, TRUE);
        gtk_box_append(GTK_BOX(text), title);
        gtk_box_append(GTK_BOX(text), under);

        const auto tool = [](const char* icon, const char* tip, std::function<void()> f) {
            GtkWidget* b = gtk_button_new_from_icon_name(icon);
            gtk_widget_add_css_class(b, "flat");
            gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
            gtk_widget_set_tooltip_text(b, tip);
            On(b, "clicked", std::move(f));
            return b;
        };
        GtkWidget* bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        for (auto set : {gtk_widget_set_margin_top, gtk_widget_set_margin_bottom}) set(bottom, 8);
        gtk_widget_set_margin_start(bottom, 12);
        gtk_widget_set_margin_end(bottom, 6);
        gtk_box_append(GTK_BOX(bottom), text);
        gtk_box_append(GTK_BOX(bottom), tool("edit-cut-symbolic", "Trim", [this, c] { Trim(c); }));
        gtk_box_append(GTK_BOX(bottom), tool("folder-open-symbolic", "Show in folder", [this, path = c.path] { Launch(path, true); }));
        gtk_box_append(GTK_BOX(bottom), tool("user-trash-symbolic", "Move to trash", [this, c] { Delete(c); }));

        GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(card, "card");
        gtk_widget_set_overflow(card, GTK_OVERFLOW_HIDDEN);
        gtk_box_append(GTK_BOX(card), play);
        gtk_box_append(GTK_BOX(card), bottom);
        return card;
    }

    void Launch(const std::string& path, bool folder) {
        GFile*           file = g_file_new_for_path(path.c_str());
        GtkFileLauncher* launcher = gtk_file_launcher_new(file);
        if (folder) gtk_file_launcher_open_containing_folder(launcher, GTK_WINDOW(window_), nullptr, nullptr, nullptr);
        else gtk_file_launcher_launch(launcher, GTK_WINDOW(window_), nullptr, nullptr, nullptr);
        g_object_unref(launcher);
        g_object_unref(file);
    }

    // To the trash, where a slip can be undone; never a delete for good.
    void Delete(const Clip& c) {
        GFile*  file = g_file_new_for_path(c.path.c_str());
        GError* e = nullptr;
        if (g_file_trash(file, nullptr, &e)) Toast("Moved to the trash: " + c.name);
        else Toast(std::string("Couldn't move it to the trash: ") + e->message);
        g_clear_error(&e);
        g_object_unref(file);
        LoadClips();
    }

    struct TrimState {
        Clip       clip;
        GtkWidget* from = nullptr;
        GtkWidget* to = nullptr;
        GtkWidget* pictures[2] = {};
        GtkWidget* labels[2] = {};
        guint      timer = 0;
        bool       closed = false;
        unsigned   shown = 0;
    };

    void Trim(const Clip& c) {
        auto s = std::make_shared<TrimState>();
        s->clip = c;
        AdwDialog* dialog = adw_dialog_new();
        adw_dialog_set_title(dialog, "Trim");
        adw_dialog_set_content_width(dialog, 760);

        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
        for (auto set : {gtk_widget_set_margin_top, gtk_widget_set_margin_bottom, gtk_widget_set_margin_start, gtk_widget_set_margin_end}) set(box, 18);
        GtkWidget* previews = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_box_set_homogeneous(GTK_BOX(previews), TRUE);
        for (int i = 0; i < 2; ++i) {
            GtkWidget* side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
            s->pictures[i] = gtk_picture_new();
            gtk_widget_set_size_request(s->pictures[i], 340, 191);
            s->labels[i] = gtk_label_new("");
            gtk_box_append(GTK_BOX(side), s->pictures[i]);
            gtk_box_append(GTK_BOX(side), s->labels[i]);
            gtk_box_append(GTK_BOX(previews), side);
        }
        gtk_box_append(GTK_BOX(box), previews);
        const auto scale = [&](double value) {
            GtkWidget* w = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, std::max(0.1, c.seconds), 0.1);
            gtk_scale_set_draw_value(GTK_SCALE(w), FALSE);
            gtk_range_set_value(GTK_RANGE(w), value);
            gtk_box_append(GTK_BOX(box), w);
            return w;
        };
        s->from = scale(0);
        s->to   = scale(c.seconds);
        GtkWidget* note = gtk_label_new("Nothing is encoded again, so the start moves back to the nearest key frame, up to 2 seconds earlier. The original is kept.");
        gtk_label_set_wrap(GTK_LABEL(note), TRUE);
        gtk_widget_add_css_class(note, "dim-label");
        gtk_box_append(GTK_BOX(box), note);
        GtkWidget* save = gtk_button_new_with_label("Save as a new clip");
        gtk_widget_add_css_class(save, "suggested-action");
        gtk_widget_add_css_class(save, "pill");
        gtk_widget_set_halign(save, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(box), save);

        for (GtkWidget* w : {s->from, s->to}) {
            On(w, "value-changed", [s, w] {
                const double a = gtk_range_get_value(GTK_RANGE(s->from)), b = gtk_range_get_value(GTK_RANGE(s->to));
                if (b - a < 0.5) {  // the handle being moved stops at the other
                    if (w == s->from) gtk_range_set_value(GTK_RANGE(w), std::max(0.0, b - 0.5));
                    else gtk_range_set_value(GTK_RANGE(w), std::min(s->clip.seconds, a + 0.5));
                }
                ShowTrim(s);
            });
        }
        On(save, "clicked", [this, s, dialog] {
            const double a = gtk_range_get_value(GTK_RANGE(s->from)), b = gtk_range_get_value(GTK_RANGE(s->to));
            Async<std::string>([path = s->clip.path, a, b]() -> std::string {
                const std::string stem = path.substr(0, path.size() - 4) + " (trimmed";
                std::string       out  = stem + ").mp4";
                for (int i = 2; fs::exists(out); ++i) out = stem + " " + std::to_string(i) + ").mp4";
                const TrimResult r = TrimClip(WideFromUtf8(path), WideFromUtf8(out), a, b);
                return r.ok ? "" : r.error.empty() ? "unknown error" : r.error;
            }, [this](std::string error) {
                Toast(error.empty() ? "Trimmed clip saved" : "Couldn't trim it: " + error);
                LoadClips();
            });
            adw_dialog_close(dialog);
        });
        On(dialog, "closed", [s] {
            s->closed = true;
            if (s->timer) g_source_remove(s->timer);
            s->timer = 0;
        });

        GtkWidget* view = adw_toolbar_view_new();
        adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
        adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), box);
        adw_dialog_set_child(dialog, view);
        ShowTrim(s);
        adw_dialog_present(dialog, GTK_WIDGET(window_));
    }

    // The labels at once, the pictures once the handle rests.
    static void ShowTrim(const std::shared_ptr<TrimState>& s) {
        const double at[2] = {gtk_range_get_value(GTK_RANGE(s->from)), gtk_range_get_value(GTK_RANGE(s->to))};
        for (int i = 0; i < 2; ++i) {
            char text[64];
            std::snprintf(text, sizeof(text), "%s %.1f s", i ? "End" : "Start", at[i]);
            gtk_label_set_text(GTK_LABEL(s->labels[i]), text);
        }
        if (s->timer) g_source_remove(s->timer);
        s->timer = g_timeout_add_full(G_PRIORITY_DEFAULT, 150, +[](gpointer data) -> gboolean {
            const auto s = *static_cast<std::shared_ptr<TrimState>*>(data);
            s->timer = 0;
            const unsigned shown = ++s->shown;
            const double   ends[2] = {gtk_range_get_value(GTK_RANGE(s->from)), std::max(0.0, gtk_range_get_value(GTK_RANGE(s->to)) - 0.05)};
            for (int i = 0; i < 2; ++i) {
                Async<GdkTexture*>([path = s->clip.path, at = ends[i]] { return ReadPicture(path, at, 680, true); }, [s, i, shown](GdkTexture* t) {
                    if (!s->closed && shown == s->shown && t) gtk_picture_set_paintable(GTK_PICTURE(s->pictures[i]), GDK_PAINTABLE(t));
                    if (t) g_object_unref(t);
                });
            }
            return G_SOURCE_REMOVE;
        }, new std::shared_ptr<TrimState>(s), [](gpointer data) { delete static_cast<std::shared_ptr<TrimState>*>(data); });
    }

    // ---- Settings

    // Changes one key: through the engine, which applies it, or in the file when none runs.
    void Change(const char* section, const char* key, JsonValue value) {
        if (updating_) return;
        JsonValue inner = JsonValue::MakeObject(), config = JsonValue::MakeObject(), req = Request("set_config");
        inner.Set(key, std::move(value));
        config.Set(section, std::move(inner));
        req.Set("config", config);
        Async<JsonValue>([req, config] {
            JsonValue a = AskEngine(req, 30000);
            if (Str(a, "error") != "not_running") return a;
            JsonValue merged = WriteSettings(LoadSettings(), JsonValue::MakeObject());
            for (const auto& [name, values] : config.obj) {
                JsonValue next = *merged.Find(name);
                for (const auto& [k, v] : values.obj) next.Set(k, v);
                merged.Set(name, std::move(next));
            }
            a.Set("ok", JsonValue::MakeBool(SaveSettings(ParseSettings(merged))));
            return a;
        }, [this](JsonValue a) {
            if (!Flag(a, "ok")) Toast(Str(a, "message"));
            else if (Flag(a, "after_recording")) Toast("Applies when the recording ends");
            Poll();
        });
    }

    struct Choice { const char* value; const char* title; };
    GtkWidget* Combo(const char* title, const char* subtitle, const std::string& now, std::vector<Choice> choices, const char* section, const char* key) {
        GtkWidget*     row = adw_combo_row_new();
        GtkStringList* names = gtk_string_list_new(nullptr);
        guint          at = 0;
        for (size_t i = 0; i < choices.size(); ++i) {
            gtk_string_list_append(names, choices[i].title);
            if (now == choices[i].value) at = static_cast<guint>(i);
        }
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
        if (subtitle) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
        adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(names));
        g_object_unref(names);
        adw_combo_row_set_selected(ADW_COMBO_ROW(row), at);
        OnNotify(row, "notify::selected", [this, row, choices = std::move(choices), section, key] {
            const guint i = adw_combo_row_get_selected(ADW_COMBO_ROW(row));
            if (i < choices.size()) Change(section, key, JsonValue::MakeStr(choices[i].value));
        });
        return row;
    }
    GtkWidget* Number(const char* title, const char* subtitle, double now, double min, double max, double step, const char* section, const char* key) {
        GtkWidget* row = adw_spin_row_new_with_range(min, max, step);
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
        if (subtitle) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
        adw_spin_row_set_value(ADW_SPIN_ROW(row), now);
        // Once the value rests: holding the button would rebuild the buffer at every step.
        auto timer = std::make_shared<guint>(0);
        OnNotify(row, "notify::value", [this, row, section, key, timer] {
            if (updating_) return;
            if (*timer) g_source_remove(*timer);
            struct Late { std::function<void()> f; };
            g_object_ref(row);
            *timer = g_timeout_add_full(G_PRIORITY_DEFAULT, 700, +[](gpointer d) -> gboolean {
                static_cast<Late*>(d)->f();
                return G_SOURCE_REMOVE;
            }, new Late{[this, row, section, key, timer] {
                *timer = 0;
                Change(section, key, JsonValue::MakeNum(adw_spin_row_get_value(ADW_SPIN_ROW(row))));
                g_object_unref(row);
            }}, [](gpointer d) { delete static_cast<Late*>(d); });
        });
        return row;
    }
    GtkWidget* Switch(const char* title, const char* subtitle, bool now, std::function<void(bool)> changed) {
        GtkWidget* row = adw_switch_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
        if (subtitle) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);
        adw_switch_row_set_active(ADW_SWITCH_ROW(row), now);
        OnNotify(row, "notify::active", [this, row, changed = std::move(changed)] {
            if (!updating_) changed(adw_switch_row_get_active(ADW_SWITCH_ROW(row)));
        });
        return row;
    }
    GtkWidget* Switch(const char* title, const char* subtitle, bool now, const char* section, const char* key) {
        return Switch(title, subtitle, now, [this, section, key](bool on) { Change(section, key, JsonValue::MakeBool(on)); });
    }

    struct SettingsData { Settings settings; std::vector<Monitor> monitors; bool wayland = false; };
    void LoadSettingsPage() {
        Async<SettingsData>([] { return SettingsData{LoadSettings(), ListMonitors(), WaylandCaptureSupported()}; }, [this](SettingsData d) {
            updating_ = true;
            adw_bin_set_child(ADW_BIN(settings_page_), BuildSettings(d));
            updating_ = false;
        });
    }

    GtkWidget* BuildSettings(const SettingsData& d) {
        const Settings& s = d.settings;
        GtkWidget* page = adw_preferences_page_new();
        const auto group = [&](const char* title, std::vector<GtkWidget*> rows, const char* description = nullptr) {
            GtkWidget* g = adw_preferences_group_new();
            adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(g), title);
            if (description) adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(g), description);
            for (GtkWidget* r : rows) adw_preferences_group_add(ADW_PREFERENCES_GROUP(g), r);
            adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(g));
        };
        group("Replay", {
            Number("Replay length", "Seconds kept ready to save", s.buffer_seconds, 5, 1800, 5, "buffer", "seconds"),
            Combo("Keep it in", "A disk buffer suits long replays", s.buffer_storage, {{"ram", "Memory"}, {"file", "A file on disk"}}, "buffer", "storage")});

        std::vector<GtkWidget*> monitors;
        monitors_ = s.monitors;
        if (d.wayland) {
            const Monitor* main = MainMonitor(d.monitors);
            if (monitors_.empty() && main) monitors_.push_back(main->name);
            for (const Monitor& m : d.monitors) {
                char size[96];
                std::snprintf(size, sizeof(size), "%d×%d at %.0f Hz", m.width, m.height, m.hz);
                const bool on = std::find(monitors_.begin(), monitors_.end(), m.name) != monitors_.end();
                monitors.push_back(Switch(m.name.c_str(), size, on, [this, name = m.name](bool now) {
                    monitors_.erase(std::remove(monitors_.begin(), monitors_.end(), name), monitors_.end());
                    if (now) monitors_.push_back(name);
                    JsonValue list = JsonValue::MakeArray();
                    for (const std::string& n : monitors_) list.arr.push_back(JsonValue::MakeStr(n));
                    Change("capture", "monitors", std::move(list));
                }));
            }
            group("Monitors", monitors, "Each makes a file of its own. With none on, the main one is recorded.");
        }
        group("Picture", {
            Number("Frame rate", nullptr, s.framerate, 10, 240, 10, "capture", "framerate"),
            Combo("Resolution", nullptr, s.resolution, {{"native", "The monitor's"}, {"1440p", "1440p"}, {"1080p", "1080p"}, {"720p", "720p"}}, "capture", "resolution"),
            Combo("Quality", "Higher makes larger files", s.quality, {{"low", "Low"}, {"medium", "Medium"}, {"high", "High"}, {"ultra", "Ultra"}, {"custom", "My own bitrate"}}, "encode", "quality_preset"),
            Number("Own bitrate", "kbps, with quality set to “My own bitrate”", s.bitrate_kbps, 500, 200000, 500, "encode", "bitrate_kbps"),
            Combo("Codec", "H.264 plays everywhere; AV1 looks better for its size. Falls back to H.264 when the GPU can't", s.codec, {{"av1", "AV1"}, {"hevc", "HEVC"}, {"h264", "H.264"}}, "encode", "video_codec"),
            Combo("Encode on", nullptr, s.adapter, {{"auto", "Automatic"}, {"nvidia", "NVIDIA"}, {"amd", "AMD"}, {"intel", "Intel"}, {"cpu", "The CPU"}}, "encode", "adapter"),
            Switch("Show the mouse pointer", nullptr, s.cursor, "capture", "capture_cursor")});
        group("Sound", {
            Switch("Desktop sound", "What you hear, on its own track", s.desktop_audio, "audio", "desktop"),
            Switch("Microphone", "On its own track", s.mic, "audio", "mic")});
        GtkWidget* folder = adw_action_row_new();
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(folder), "Folder");
        adw_action_row_set_subtitle(ADW_ACTION_ROW(folder), s.output_root.c_str());
        GtkWidget* pick = gtk_button_new_with_label("Change");
        gtk_widget_set_valign(pick, GTK_ALIGN_CENTER);
        On(pick, "clicked", [this] { PickFolder(); });
        adw_action_row_add_suffix(ADW_ACTION_ROW(folder), pick);
        group("Files", {folder,
            Switch("A folder per game", nullptr, s.per_game_folders, "output", "per_game_folders"),
            Switch("Notifications", "When a clip or recording is saved", s.notifications, "notifications", "enabled")});
        return page;
    }

    void PickFolder() {
        GtkFileDialog* dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, "Where clips go");
        gtk_file_dialog_select_folder(dialog, GTK_WINDOW(window_), nullptr, +[](GObject* source, GAsyncResult* r, gpointer self) {
            GFile* file = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), r, nullptr);
            if (!file) return;
            char* path = g_file_get_path(file);
            auto* w = static_cast<Window*>(self);
            if (path) {
                w->Change("output", "root", JsonValue::MakeStr(path));
                g_timeout_add_once(400, +[](gpointer s) { static_cast<Window*>(s)->LoadSettingsPage(); }, w);
            }
            g_free(path);
            g_object_unref(file);
        }, this);
        g_object_unref(dialog);
    }

    AdwApplicationWindow* window_;
    AdwViewStack*         stack_;
    AdwToastOverlay*      toasts_;
    GtkLabel*             state_;
    GtkLabel*             detail_;
    GtkWidget *start_, *save_, *record_, *replay_, *screens_, *sound_;
    GtkWidget*            clip_grid_;
    GtkStack*             clip_stack_;
    GtkWidget*            settings_page_;
    std::vector<std::string> monitors_;
    guint    timer_ = 0;
    unsigned clip_load_ = 0;
    bool     polling_ = false, updating_ = false, recording_ = false;
};

// One window for the program's life: closing it ends the program, so nothing outlives it.
Window* g_window = nullptr;

int CommandLine(GApplication* app, GApplicationCommandLine* line, gpointer) {
    int    argc = 0;
    char** argv = g_application_command_line_get_arguments(line, &argc);
    std::string page;
    bool        toggle = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--toggle") toggle = true;
        else if (arg == "home" || arg == "clips" || arg == "settings") page = arg;
    }
    g_strfreev(argv);
    if (!g_window) {
        GtkCssProvider* css = gtk_css_provider_new();
        gtk_css_provider_load_from_string(css, kCss);
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_object_unref(css);
        g_window = new Window(GTK_APPLICATION(app));
    } else if (toggle) {
        g_application_quit(app);
        return 0;
    }
    if (!page.empty()) g_window->ShowPage(page.c_str());
    gtk_window_present(g_window->Get());
    return 0;
}

}  // namespace
}  // namespace ombra::lin

int main(int argc, char** argv) {
    ombra::Log::SetEcho(false);
    AdwApplication* app = adw_application_new(ombra::lin::kAppId, G_APPLICATION_HANDLES_COMMAND_LINE);
    g_signal_connect(app, "command-line", G_CALLBACK(ombra::lin::CommandLine), nullptr);
    // The page's work off the main thread may still be running: leave without tearing down under it.
    const int result = g_application_run(G_APPLICATION(app), argc, argv);
    std::_Exit(result);
}
