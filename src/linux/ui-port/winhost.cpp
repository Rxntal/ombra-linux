// The overlay's window on Linux: user32's windows, messages and timers for src/ombra-ui, over GTK. A shown
// window is a layer-shell surface at its place on its monitor, or a borderless fullscreen window where the desktop
// has no layer shell (GNOME). Everything here is the main thread's, but PostMessageW and IsWindow.
#include "ombra_gfx.h"

#include "linux/desktop.h"
#include "ombra/json.h"
#include "ombra/log.h"
#include "ombra/util.h"

#include <gtk/gtk.h>
#include <gtk4-layer-shell.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>

using ombra::NarrowUtf8;
using ombra::WideFromUtf8;

struct HWND__ {
    WNDPROC      proc = nullptr;
    LONG_PTR     user = 0;
    bool         message_only = false, visible = false, takes_keys = true;
    RECT         at{};  // in pixels, on the desktop
    double       scale = 1;
    HMONITOR     monitor = nullptr;
    GtkWidget   *window = nullptr, *picture = nullptr;
    GtkIMContext* im = nullptr;
    IDCompositionTarget* composed = nullptr;
    guint        tick = 0;  // redraws the tree while it moves
    bool         click_through = false;
    std::map<UINT_PTR, guint> timers;
};

namespace {

std::mutex                     g_mutex;  // the queue and the set of windows
std::deque<MSG>                g_queue;
std::set<HWND>                 g_windows;
std::map<std::wstring, WNDPROC> g_classes;
std::set<int>                  g_down;  // held keys and mouse buttons, by VK
HWND                           g_capture = nullptr;
std::optional<POINT>           g_pointer;  // on the desktop, once it has been over a window of ours
const wchar_t*                 g_cursor = IDC_ARROW;
bool                           g_layer_shell = false;

struct Screen { GdkMonitor* gdk; RECT at; double scale; std::wstring name; int mhz; };

bool HaveDisplay() {
    static const bool have = [] {
        if (!gtk_init_check()) return false;
        g_layer_shell = gtk_layer_is_supported();
        return true;
    }();
    return have;
}

const std::vector<Screen>& Screens() {
    static std::vector<Screen> screens;
    static int64_t             read_at = 0;
    if (!screens.empty() && ombra::QpcNow() - read_at < 500'000'000) return screens;
    read_at = ombra::QpcNow();
    std::vector<Screen> now;
    if (HaveDisplay()) {
        GListModel* list = gdk_display_get_monitors(gdk_display_get_default());
        for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
            auto*        m = GDK_MONITOR(g_list_model_get_item(list, i));
            GdkRectangle r;
            gdk_monitor_get_geometry(m, &r);
            const double s = gdk_monitor_get_scale(m);
            const auto   px = [&](int v) { return static_cast<LONG>(std::lround(v * s)); };
            const char*  name = gdk_monitor_get_connector(m);
            now.push_back({m, {px(r.x), px(r.y), px(r.x) + px(r.width), px(r.y) + px(r.height)}, s, WideFromUtf8(name ? name : ""), gdk_monitor_get_refresh_rate(m)});
            g_object_unref(m);  // the display holds it
        }
    }
    if (now.empty()) now.push_back({nullptr, {0, 0, 1920, 1080}, 1, L"", 60000});
    screens = std::move(now);
    return screens;
}
const Screen& Of(HMONITOR m) {
    const auto& s = Screens();
    return s[std::min(reinterpret_cast<uintptr_t>(m) - 1, s.size() - 1)];
}
HMONITOR Handle(size_t i) { return reinterpret_cast<HMONITOR>(i + 1); }

void Push(MSG m) {
    m.time = GetTickCount();
    std::lock_guard<std::mutex> lock(g_mutex);
    // Only where the pointer is now matters.
    if (m.message == WM_MOUSEMOVE && !g_queue.empty() && g_queue.back().message == WM_MOUSEMOVE && g_queue.back().hwnd == m.hwnd) g_queue.back() = m;
    else g_queue.push_back(m);
}

// ---- input ----

LPARAM Client(HWND h, double x, double y) {
    const int px = static_cast<int>(std::lround(x * h->scale)), py = static_cast<int>(std::lround(y * h->scale));
    g_pointer = POINT{h->at.left + px, h->at.top + py};
    return MAKELPARAM(px, py);
}

void OnMotion(GtkEventControllerMotion*, double x, double y, gpointer w) {
    auto* h = static_cast<HWND>(w);
    Push({h, WM_MOUSEMOVE, g_down.contains(VK_LBUTTON) ? MK_LBUTTON : 0u, Client(h, x, y), 0, {}});
}
void OnLeave(GtkEventControllerMotion*, gpointer w) { Push({static_cast<HWND>(w), WM_MOUSELEAVE, 0, 0, 0, {}}); }

void OnPress(GtkGestureClick* g, int, double x, double y, gpointer w) {
    auto*       h  = static_cast<HWND>(w);
    const guint b  = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
    const LPARAM at = Client(h, x, y);
    if (b == GDK_BUTTON_PRIMARY) g_down.insert(VK_LBUTTON);
    if (b == GDK_BUTTON_PRIMARY) Push({h, WM_LBUTTONDOWN, MK_LBUTTON, at, 0, {}});
    if (b == GDK_BUTTON_SECONDARY) Push({h, WM_RBUTTONDOWN, 0, at, 0, {}});
}
void OnRelease(GtkGestureClick* g, int, double x, double y, gpointer w) {
    auto*       h  = static_cast<HWND>(w);
    const guint b  = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
    const LPARAM at = Client(h, x, y);
    if (b == GDK_BUTTON_PRIMARY) {
        g_down.erase(VK_LBUTTON);
        Push({h, WM_LBUTTONUP, 0, at, 0, {}});
    }
    if (b == GDK_BUTTON_SECONDARY) {
        Push({h, WM_RBUTTONUP, 0, at, 0, {}});
        Push({h, WM_CONTEXTMENU, 0, MAKELPARAM(g_pointer->x, g_pointer->y), 0, {}});  // as DefWindowProc does
    }
}
// The press is over without a release here: the compositor took the pointer.
void OnCancel(GtkGesture*, GdkEventSequence*, gpointer w) {
    if (g_down.erase(VK_LBUTTON)) Push({static_cast<HWND>(w), WM_CAPTURECHANGED, 0, 0, 0, {}});
}
gboolean OnScroll(GtkEventControllerScroll* c, double, double dy, gpointer w) {
    if (gtk_event_controller_scroll_get_unit(c) == GDK_SCROLL_UNIT_SURFACE) dy /= 40;  // a touchpad's, in pixels
    const int d = static_cast<int>(std::lround(-dy * WHEEL_DELTA));
    const POINT at = g_pointer.value_or(POINT{});
    if (d) Push({static_cast<HWND>(w), WM_MOUSEWHEEL, static_cast<WPARAM>(MAKELONG(0, d)), MAKELPARAM(at.x, at.y), 0, {}});
    return TRUE;
}

int VkOf(guint key, guint code) {
    if (key >= GDK_KEY_a && key <= GDK_KEY_z) return 'A' + static_cast<int>(key - GDK_KEY_a);
    if (key >= GDK_KEY_A && key <= GDK_KEY_Z) return 'A' + static_cast<int>(key - GDK_KEY_A);
    if (key >= GDK_KEY_F1 && key <= GDK_KEY_F24) return VK_F1 + static_cast<int>(key - GDK_KEY_F1);
    if (key >= GDK_KEY_KP_0 && key <= GDK_KEY_KP_9) return VK_NUMPAD0 + static_cast<int>(key - GDK_KEY_KP_0);
    static const std::map<guint, int> kNamed = {
        {GDK_KEY_BackSpace, VK_BACK}, {GDK_KEY_Tab, VK_TAB}, {GDK_KEY_ISO_Left_Tab, VK_TAB}, {GDK_KEY_Return, VK_RETURN}, {GDK_KEY_KP_Enter, VK_RETURN},
        {GDK_KEY_Shift_L, VK_SHIFT}, {GDK_KEY_Shift_R, VK_SHIFT}, {GDK_KEY_Control_L, VK_CONTROL}, {GDK_KEY_Control_R, VK_CONTROL}, {GDK_KEY_Alt_L, VK_MENU},
        {GDK_KEY_Alt_R, VK_MENU}, {GDK_KEY_ISO_Level3_Shift, VK_MENU}, {GDK_KEY_Meta_L, VK_MENU}, {GDK_KEY_Super_L, VK_LWIN}, {GDK_KEY_Super_R, VK_RWIN},
        {GDK_KEY_Pause, VK_PAUSE}, {GDK_KEY_Caps_Lock, VK_CAPITAL}, {GDK_KEY_Escape, VK_ESCAPE}, {GDK_KEY_space, VK_SPACE}, {GDK_KEY_Page_Up, VK_PRIOR},
        {GDK_KEY_Page_Down, VK_NEXT}, {GDK_KEY_End, VK_END}, {GDK_KEY_Home, VK_HOME}, {GDK_KEY_Left, VK_LEFT}, {GDK_KEY_Up, VK_UP}, {GDK_KEY_Right, VK_RIGHT},
        {GDK_KEY_Down, VK_DOWN}, {GDK_KEY_Print, VK_SNAPSHOT}, {GDK_KEY_Sys_Req, VK_SNAPSHOT}, {GDK_KEY_Insert, VK_INSERT}, {GDK_KEY_Delete, VK_DELETE}, {GDK_KEY_Menu, VK_APPS},
        {GDK_KEY_KP_Multiply, VK_MULTIPLY}, {GDK_KEY_KP_Add, VK_ADD}, {GDK_KEY_KP_Subtract, VK_SUBTRACT}, {GDK_KEY_KP_Decimal, VK_DECIMAL}, {GDK_KEY_KP_Divide, VK_DIVIDE},
        {GDK_KEY_Num_Lock, VK_NUMLOCK}, {GDK_KEY_Scroll_Lock, VK_SCROLL}, {GDK_KEY_KP_Left, VK_LEFT}, {GDK_KEY_KP_Right, VK_RIGHT}, {GDK_KEY_KP_Up, VK_UP}, {GDK_KEY_KP_Down, VK_DOWN},
        {GDK_KEY_KP_Home, VK_HOME}, {GDK_KEY_KP_End, VK_END}, {GDK_KEY_KP_Page_Up, VK_PRIOR}, {GDK_KEY_KP_Page_Down, VK_NEXT}, {GDK_KEY_KP_Insert, VK_INSERT}, {GDK_KEY_KP_Delete, VK_DELETE},
    };
    if (const auto it = kNamed.find(key); it != kNamed.end()) return it->second;
    // The rest by place on the keyboard, named as on a US one: a layout with other letters keeps its shortcuts.
    static const std::map<guint, int> kByPlace = [] {
        std::map<guint, int> m;
        const auto row = [&](guint first, std::initializer_list<int> keys) { for (const int k : keys) m[first++ + 8] = k; };  // evdev's code + 8
        row(2, {'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', VK_OEM_MINUS, VK_OEM_PLUS});
        row(16, {'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', VK_OEM_4, VK_OEM_6});
        row(30, {'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', VK_OEM_1, VK_OEM_7, VK_OEM_3});
        row(43, {VK_OEM_5, 'Z', 'X', 'C', 'V', 'B', 'N', 'M', VK_OEM_COMMA, VK_OEM_PERIOD, VK_OEM_2});
        m[86 + 8] = VK_OEM_102;
        return m;
    }();
    const auto it = kByPlace.find(code);
    return it != kByPlace.end() ? it->second : 0;
}

void OnText(GtkIMContext*, const char* text, gpointer w) {
    for (const wchar_t c : WideFromUtf8(text)) Push({static_cast<HWND>(w), WM_CHAR, static_cast<WPARAM>(c), 1, 0, {}});
}

int Unshifted(GtkEventControllerKey* c, guint key, guint code) {
    guint plain = key;
    gdk_display_translate_key(gtk_widget_get_display(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c))), code, static_cast<GdkModifierType>(0),
                              gtk_event_controller_key_get_group(c), &plain, nullptr, nullptr, nullptr);
    // The number pad's digits are its shifted level.
    return VkOf(key >= GDK_KEY_KP_0 && key <= GDK_KEY_KP_9 ? key : plain, code);
}

gboolean OnKeyDown(GtkEventControllerKey* c, guint key, guint code, GdkModifierType state, gpointer w) {
    auto*     h  = static_cast<HWND>(w);
    const int vk = Unshifted(c, key, code);
    const bool repeat = vk && !g_down.insert(vk).second;
    const bool ctrl = g_down.contains(VK_CONTROL) || (state & GDK_CONTROL_MASK), alt = g_down.contains(VK_MENU) || (state & GDK_ALT_MASK);
    const LPARAM lp = 1 | (repeat ? LPARAM{1} << 30 : 0);
    if (vk) Push({h, (alt && !ctrl) || vk == VK_F10 ? WM_SYSKEYDOWN : WM_KEYDOWN, static_cast<WPARAM>(vk), lp, 0, {}});
    if (ctrl && !alt && vk >= 'A' && vk <= 'Z') Push({h, WM_CHAR, static_cast<WPARAM>(vk - 'A' + 1), lp, 0, {}});
    else if (vk == VK_BACK || vk == VK_TAB || vk == VK_RETURN || vk == VK_ESCAPE) Push({h, WM_CHAR, static_cast<WPARAM>(vk), lp, 0, {}});
    else if (!alt || key != static_cast<guint>(vk)) gtk_im_context_filter_keypress(h->im, gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(c)));
    return TRUE;
}
void OnKeyUp(GtkEventControllerKey* c, guint key, guint code, GdkModifierType, gpointer w) {
    auto*      h   = static_cast<HWND>(w);
    const int  vk  = Unshifted(c, key, code);
    const bool sys = g_down.contains(VK_MENU) && !g_down.contains(VK_CONTROL);
    g_down.erase(vk);
    if (vk) Push({h, sys || vk == VK_F10 ? WM_SYSKEYUP : WM_KEYUP, static_cast<WPARAM>(vk), 1, 0, {}});
    gtk_im_context_filter_keypress(h->im, gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(c)));
}
void OnActive(GObject* window, GParamSpec*, gpointer w) {
    auto*      h  = static_cast<HWND>(w);
    const bool on = gtk_window_is_active(GTK_WINDOW(window));
    if (!on) g_down.clear();  // their releases go elsewhere
    if (on) gtk_im_context_focus_in(h->im); else gtk_im_context_focus_out(h->im);
    Push({h, on ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0, 0, {}});
}
gboolean OnCloseRequest(GtkWindow*, gpointer w) {
    Push({static_cast<HWND>(w), WM_CLOSE, 0, 0, 0, {}});
    return TRUE;
}

// Over its whole monitor, or a popup at its place there.
void Place(HWND h) {
    if (!h->window || !g_layer_shell) return;
    auto*         w = GTK_WINDOW(h->window);
    const Screen& s = Of(h->monitor);
    const RECT&   a = h->at;
    const bool    whole = a.left <= s.at.left && a.top <= s.at.top && a.right >= s.at.right && a.bottom >= s.at.bottom;
    const auto    dip = [&](LONG px) { return static_cast<int>(std::lround(px / h->scale)); };
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_TOP, TRUE);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_RIGHT, whole);
    gtk_layer_set_anchor(w, GTK_LAYER_SHELL_EDGE_BOTTOM, whole);
    gtk_layer_set_margin(w, GTK_LAYER_SHELL_EDGE_LEFT, whole ? 0 : dip(a.left - s.at.left));
    gtk_layer_set_margin(w, GTK_LAYER_SHELL_EDGE_TOP, whole ? 0 : dip(a.top - s.at.top));
    gtk_widget_set_size_request(h->picture, whole ? -1 : dip(a.right - a.left), whole ? -1 : dip(a.bottom - a.top));
}

// Clicks go to what is under it.
void OnMap(GtkWidget* window, gpointer w) {
    if (!static_cast<HWND>(w)->click_through) return;
    cairo_region_t* none = cairo_region_create();
    gdk_surface_set_input_region(gtk_native_get_surface(GTK_NATIVE(window)), none);
    cairo_region_destroy(none);
}

void MakeWidgets(HWND h) {
    static const bool styled = [] {
        GtkCssProvider* css = gtk_css_provider_new();
        gtk_css_provider_load_from_string(css, "window.ombra, window.ombra > * { background: transparent; box-shadow: none; border-radius: 0; margin: 0; padding: 0; }");
        gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
        return true;
    }();
    (void)styled;
    const Screen& s = Of(h->monitor);
    h->window = gtk_window_new();
    gtk_widget_add_css_class(h->window, "ombra");
    gtk_window_set_title(GTK_WINDOW(h->window), "Ombra");
    gtk_window_set_decorated(GTK_WINDOW(h->window), FALSE);
    if (g_layer_shell) {
        gtk_layer_init_for_window(GTK_WINDOW(h->window));
        gtk_layer_set_namespace(GTK_WINDOW(h->window), "ombra");
        gtk_layer_set_layer(GTK_WINDOW(h->window), GTK_LAYER_SHELL_LAYER_OVERLAY);
        gtk_layer_set_monitor(GTK_WINDOW(h->window), s.gdk);
        gtk_layer_set_exclusive_zone(GTK_WINDOW(h->window), -1);
        gtk_layer_set_keyboard_mode(GTK_WINDOW(h->window), h->takes_keys ? GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE : GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    } else {
        gtk_window_fullscreen_on_monitor(GTK_WINDOW(h->window), s.gdk);
    }
    h->picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(h->picture), GTK_CONTENT_FIT_FILL);
    gtk_picture_set_can_shrink(GTK_PICTURE(h->picture), TRUE);
    gtk_window_set_child(GTK_WINDOW(h->window), h->picture);
    Place(h);
    g_signal_connect_after(h->window, "map", G_CALLBACK(OnMap), h);

    h->im = gtk_im_multicontext_new();
    gtk_im_context_set_client_widget(h->im, h->picture);
    g_signal_connect(h->im, "commit", G_CALLBACK(OnText), h);
    GtkEventController* key = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key, GTK_PHASE_CAPTURE);
    g_signal_connect(key, "key-pressed", G_CALLBACK(OnKeyDown), h);
    g_signal_connect(key, "key-released", G_CALLBACK(OnKeyUp), h);
    gtk_widget_add_controller(h->window, key);
    GtkEventController* motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "motion", G_CALLBACK(OnMotion), h);
    g_signal_connect(motion, "enter", G_CALLBACK(OnMotion), h);
    g_signal_connect(motion, "leave", G_CALLBACK(OnLeave), h);
    gtk_widget_add_controller(h->picture, motion);
    GtkGesture* click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
    g_signal_connect(click, "pressed", G_CALLBACK(OnPress), h);
    g_signal_connect(click, "released", G_CALLBACK(OnRelease), h);
    g_signal_connect(click, "cancel", G_CALLBACK(OnCancel), h);
    gtk_widget_add_controller(h->picture, GTK_EVENT_CONTROLLER(click));
    GtkEventController* scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    g_signal_connect(scroll, "scroll", G_CALLBACK(OnScroll), h);
    gtk_widget_add_controller(h->picture, scroll);
    g_signal_connect(h->window, "notify::is-active", G_CALLBACK(OnActive), h);
    g_signal_connect(h->window, "close-request", G_CALLBACK(OnCloseRequest), h);
}

}  // namespace

// ---- windows ----

ATOM RegisterClassExW(const WNDCLASSEXW* c) { g_classes[c->lpszClassName] = c->lpfnWndProc; return 1; }

HWND CreateWindowExW(DWORD ex, const wchar_t* cls, const wchar_t*, DWORD, int x, int y, int w, int ht, HWND parent, HMENU, HINSTANCE, void* param) {
    const auto c = g_classes.find(cls);
    if (c == g_classes.end()) return nullptr;
    auto* h = new HWND__;
    h->proc = c->second;
    h->at   = {x, y, x + w, y + ht};
    h->message_only = parent == HWND_MESSAGE;
    h->takes_keys   = !(ex & WS_EX_NOACTIVATE);
    h->click_through = ex & WS_EX_TRANSPARENT;
    if (!h->message_only) {
        if (!HaveDisplay()) { delete h; return nullptr; }
        h->monitor = MonitorFromRect(&h->at, MONITOR_DEFAULTTONEAREST);
        h->scale   = Of(h->monitor).scale;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_windows.insert(h);
    }
    CREATESTRUCTW made{param};
    h->proc(h, WM_NCCREATE, 0, reinterpret_cast<LPARAM>(&made));
    h->proc(h, WM_CREATE, 0, reinterpret_cast<LPARAM>(&made));
    return h;
}

BOOL DestroyWindow(HWND h) {
    if (!IsWindow(h)) return FALSE;
    h->proc(h, WM_DESTROY, 0, 0);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_windows.erase(h);
        std::erase_if(g_queue, [h](const MSG& m) { return m.hwnd == h; });
    }
    if (g_capture == h) g_capture = nullptr;
    for (const auto& [id, source] : h->timers) g_source_remove(source);
    if (h->window) {
        g_signal_handlers_disconnect_by_data(h->window, h);
        if (h->tick) gtk_widget_remove_tick_callback(h->picture, h->tick);
        gtk_window_destroy(GTK_WINDOW(h->window));
        g_object_unref(h->im);
        gdk_display_flush(gdk_display_get_default());
    }
    delete h;
    return TRUE;
}

BOOL ShowWindow(HWND h, int how) {
    const bool was = h->visible;
    h->visible = how != SW_HIDE;
    if (h->message_only) return was;
    if (h->visible && !h->window) MakeWidgets(h);
    if (h->window) {
        if (h->visible) gtk_window_present(GTK_WINDOW(h->window));
        else gtk_widget_set_visible(h->window, FALSE);
    }
    return was;
}
BOOL IsWindow(HWND h) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_windows.contains(h);
}
BOOL IsWindowVisible(HWND h) { return IsWindow(h) && h->visible; }
LONG_PTR SetWindowLongPtrW(HWND h, int what, LONG_PTR v) { return what == GWLP_USERDATA ? std::exchange(h->user, v) : 0; }
LONG_PTR GetWindowLongPtrW(HWND h, int what) { return what == GWLP_USERDATA ? h->user : 0; }
BOOL GetWindowRect(HWND h, RECT* r) { *r = h->at; return TRUE; }
BOOL GetClientRect(HWND h, RECT* r) { *r = {0, 0, h->at.right - h->at.left, h->at.bottom - h->at.top}; return TRUE; }
BOOL SetWindowPos(HWND h, HWND, int x, int y, int w, int ht, UINT flags) {
    RECT at = h->at;
    if (!(flags & SWP_NOMOVE)) at = {x, y, x + at.right - at.left, y + at.bottom - at.top};
    if (!(flags & SWP_NOSIZE)) at.right = at.left + w, at.bottom = at.top + ht;
    if (!h->message_only && ::memcmp(&at, &h->at, sizeof(at)) != 0) {
        h->at = at;
        h->monitor = MonitorFromRect(&h->at, MONITOR_DEFAULTTONEAREST);
        h->scale   = Of(h->monitor).scale;
        Place(h);
    }
    if (flags & SWP_SHOWWINDOW) ShowWindow(h, SW_SHOW);
    if (flags & SWP_HIDEWINDOW) ShowWindow(h, SW_HIDE);
    return TRUE;
}

// ---- what a window shows ----

namespace {

void Show(HWND window, cairo_surface_t* s) {
    if (!window->window) MakeWidgets(window);  // a frame before it shows
    cairo_surface_flush(s);
    const int    w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    const size_t stride = static_cast<size_t>(cairo_image_surface_get_stride(s));
    GBytes*      bytes   = g_bytes_new(cairo_image_surface_get_data(s), stride * static_cast<size_t>(h));
    GdkTexture*  texture = gdk_memory_texture_new(w, h, GDK_MEMORY_B8G8R8A8_PREMULTIPLIED, bytes, stride);
    gtk_picture_set_paintable(GTK_PICTURE(window->picture), GDK_PAINTABLE(texture));
    g_object_unref(texture);
    g_bytes_unref(bytes);
}

void Draw(cairo_t* c, const IDCompositionVisual& v, int64_t now, bool& more) {
    const float opacity = v.effect ? std::clamp(v.effect->opacity.At(now, more), 0.0f, 1.0f) : 1.0f;
    const float x = v.x.At(now, more), y = v.y.At(now, more);
    cairo_save(c);
    cairo_translate(c, x, y);
    if (v.clip) {
        const double l = v.clip->left.At(now, more), t = v.clip->top.At(now, more), r = v.clip->right.At(now, more), b = v.clip->bottom.At(now, more);
        const double k = std::max(0.0, std::min({static_cast<double>(v.clip->radius), (r - l) / 2, (b - t) / 2}));
        cairo_new_path(c);
        if (r > l && b > t) {
            cairo_arc(c, r - k, t + k, k, -G_PI_2, 0);
            cairo_arc(c, r - k, b - k, k, 0, G_PI_2);
            cairo_arc(c, l + k, b - k, k, G_PI_2, G_PI);
            cairo_arc(c, l + k, t + k, k, G_PI, 3 * G_PI_2);
            cairo_close_path(c);
        }
        cairo_clip(c);
    }
    if (opacity < 1) cairo_push_group(c);
    ID3D11Texture2D* own = v.chain ? v.chain->buffer.Get() : v.surface ? v.surface->picture.Get() : nullptr;
    if (own) {
        cairo_set_source_surface(c, own->surface, 0, 0);
        cairo_paint(c);
    }
    for (const auto& child : v.children) Draw(c, *child.Get(), now, more);
    if (opacity < 1) {
        cairo_pop_group_to_source(c);
        cairo_paint_with_alpha(c, opacity);
    }
    cairo_restore(c);
}

// False once nothing moves.
bool Compose(HWND h) {
    if (!h->composed || !h->composed->root) return false;
    cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, h->at.right - h->at.left, h->at.bottom - h->at.top);
    cairo_t*         c = cairo_create(s);
    bool             more = false;
    Draw(c, *h->composed->root.Get(), ombra::QpcNow(), more);
    cairo_destroy(c);
    Show(h, s);
    cairo_surface_destroy(s);
    return more;
}
gboolean OnTick(GtkWidget*, GdkFrameClock*, gpointer w) {
    auto* h = static_cast<HWND>(w);
    if (Compose(h)) return G_SOURCE_CONTINUE;
    h->tick = 0;
    return G_SOURCE_REMOVE;
}
void Update(HWND h) {
    if (Compose(h) && !h->tick) h->tick = gtk_widget_add_tick_callback(h->picture, OnTick, h, nullptr);
}

}  // namespace

void CompositionValue::Set(IDCompositionAnimation* a) { moving = a; since = ombra::QpcNow(); }
IDCompositionTarget::IDCompositionTarget(HWND h) : window(h) { if (IsWindow(h)) h->composed = this; }
IDCompositionTarget::~IDCompositionTarget() { if (IsWindow(window) && window->composed == this) window->composed = nullptr; }

HRESULT IDCompositionDevice::Commit() {
    std::vector<HWND> all;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        all.assign(g_windows.begin(), g_windows.end());
    }
    for (HWND h : all)
        if (h->composed && h->composed->root && !h->composed->root->Plain()) Update(h);
    return S_OK;
}

HRESULT IDXGISwapChain1::Present(UINT, UINT) {
    if (!IsWindow(window) || window->message_only) return S_OK;
    if (window->composed && window->composed->root && !window->composed->root->Plain()) Update(window);
    else Show(window, buffer->surface);
    return S_OK;
}

// ---- the window in front, another program's: where a popup goes ----

namespace { HWND g_front = nullptr; }
HWND GetForegroundWindow() { return g_front; }
void FrontFromDesktop() {
    if (!HaveDisplay()) return;
    for (const ombra::lin::Window& w : ombra::lin::ListWindows()) {
        if (!w.focused) continue;
        for (const Screen& s : Screens()) {
            if (s.name != WideFromUtf8(w.monitor)) continue;
            g_front = new HWND__;
            g_front->message_only = true;
            g_front->at = s.at;
            std::lock_guard<std::mutex> lock(g_mutex);
            g_windows.insert(g_front);
            return;
        }
    }
}
bool HaveLayerShell() { return HaveDisplay() && g_layer_shell; }

DWORD DCompositionWaitForCompositorClock(UINT n, const HANDLE* handles, DWORD) {
    static const DWORD ms = static_cast<DWORD>(1000 / std::clamp(Screens()[0].mhz / 1000, 30, 120));
    return WaitForMultipleObjects(n, handles, FALSE, ms);  // the timeout is the tick
}

// ---- messages ----

BOOL PostMessageW(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (h && !IsWindow(h)) return FALSE;
    Push({h, m, w, l, 0, {}});
    g_main_context_wakeup(nullptr);
    return TRUE;
}
LRESULT SendMessageW(HWND h, UINT m, WPARAM w, LPARAM l) { return IsWindow(h) ? h->proc(h, m, w, l) : 0; }

BOOL PeekMessageW(MSG* m, HWND, UINT first, UINT last, UINT remove) {
    for (int turn = 0; turn < 2; ++turn) {
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const auto it = std::find_if(g_queue.begin(), g_queue.end(), [&](const MSG& q) { return (!first && !last) || (q.message >= first && q.message <= last); });
            if (it != g_queue.end()) {
                *m = *it;
                if (remove & PM_REMOVE) g_queue.erase(it);
                return TRUE;
            }
        }
        if (turn == 0) while (g_main_context_iteration(nullptr, FALSE)) {}
    }
    return FALSE;
}
BOOL GetMessageW(MSG* m, HWND, UINT, UINT) {
    // The desktop's events first: a queue that never empties would hold back input and the frames drawn.
    g_main_context_iteration(nullptr, FALSE);
    while (!PeekMessageW(m, nullptr, 0, 0, PM_REMOVE)) g_main_context_iteration(nullptr, TRUE);
    return m->message != WM_QUIT;
}
LRESULT DispatchMessageW(const MSG* m) { return m->hwnd ? SendMessageW(m->hwnd, m->message, m->wParam, m->lParam) : 0; }
void PostQuitMessage(int code) { PostMessageW(nullptr, WM_QUIT, static_cast<WPARAM>(code), 0); }

DWORD MsgWaitForMultipleObjects(DWORD n, const HANDLE* h, BOOL, DWORD ms, DWORD) {
    const int64_t end = ombra::QpcNow() + int64_t{ms} * 1'000'000;
    for (;;) {
        if (n) if (const DWORD r = WaitForMultipleObjects(n, h, FALSE, 0); r != WAIT_TIMEOUT) return r;
        MSG m;
        if (PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE)) return WAIT_OBJECT_0 + n;
        if (ms != INFINITE && ombra::QpcNow() >= end) return WAIT_TIMEOUT;
        ::Sleep(5);
    }
}

namespace {
struct Timer { HWND h; UINT_PTR id; };
}
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, void*) {
    KillTimer(h, id);
    h->timers[id] = g_timeout_add_full(
        G_PRIORITY_DEFAULT, std::max(ms, 10u),
        [](gpointer p) -> gboolean {
            const auto* t = static_cast<const Timer*>(p);
            std::lock_guard<std::mutex> lock(g_mutex);
            // One waiting is enough, as on Windows.
            if (std::none_of(g_queue.begin(), g_queue.end(), [t](const MSG& m) { return m.hwnd == t->h && m.message == WM_TIMER && m.wParam == t->id; }))
                g_queue.push_back({t->h, WM_TIMER, t->id, 0, 0, {}});
            return G_SOURCE_CONTINUE;
        },
        new Timer{h, id}, [](gpointer p) { delete static_cast<Timer*>(p); });
    return id;
}
BOOL KillTimer(HWND h, UINT_PTR id) {
    const auto it = h->timers.find(id);
    if (it == h->timers.end()) return FALSE;
    g_source_remove(it->second);
    h->timers.erase(it);
    return TRUE;
}
UINT RegisterWindowMessageW(const wchar_t* name) {
    static std::mutex                    mutex;
    static std::map<std::wstring, UINT> ids;
    std::lock_guard<std::mutex> lock(mutex);
    return ids.try_emplace(name, 0xC000 + static_cast<UINT>(ids.size())).first->second;
}

// ---- the mouse and the keyboard ----

short GetKeyState(int vk) { return g_down.contains(vk) ? static_cast<short>(0x8000) : 0; }
HWND SetCapture(HWND h) { return std::exchange(g_capture, h); }
BOOL ReleaseCapture() {
    if (HWND was = std::exchange(g_capture, nullptr)) SendMessageW(was, WM_CAPTURECHANGED, 0, 0);
    return TRUE;
}
HWND GetCapture() { return g_capture; }
BOOL GetCursorPos(POINT* p) {
    if (g_pointer) { *p = *g_pointer; return TRUE; }
    // No window of ours has met it yet: Hyprland tells, elsewhere it counts as on the first monitor.
    *p = {(Screens()[0].at.left + Screens()[0].at.right) / 2, (Screens()[0].at.top + Screens()[0].at.bottom) / 2};
    try {
        const ombra::JsonValue at = ombra::ParseJson(ombra::lin::AskHyprland("j/cursorpos"));
        const auto *x = at.Find("x"), *y = at.Find("y");
        if (!x || !y || !HaveDisplay()) return TRUE;
        for (const Screen& s : Screens()) {
            GdkRectangle r;
            gdk_monitor_get_geometry(s.gdk, &r);
            if (x->num >= r.x && x->num < r.x + r.width && y->num >= r.y && y->num < r.y + r.height)
                *p = {s.at.left + static_cast<LONG>((x->num - r.x) * s.scale), s.at.top + static_cast<LONG>((y->num - r.y) * s.scale)};
        }
    } catch (const std::string&) {
    }
    return TRUE;
}
BOOL ScreenToClient(HWND h, POINT* p) { p->x -= h->at.left; p->y -= h->at.top; return TRUE; }
BOOL ClientToScreen(HWND h, POINT* p) { p->x += h->at.left; p->y += h->at.top; return TRUE; }
HCURSOR SetCursor(HCURSOR c) {
    std::vector<HWND> all;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        all.assign(g_windows.begin(), g_windows.end());
    }
    for (HWND h : all) if (h->window) gtk_widget_set_cursor_from_name(h->window, NarrowUtf8(c).c_str());
    return std::exchange(g_cursor, c);
}
BOOL GetLastInputInfo(LASTINPUTINFO* i) { i->dwTime = GetTickCount(); return TRUE; }
int  GetSystemMetrics(int what) {
    const RECT& r = Screens()[0].at;
    return what == SM_CXSCREEN ? r.right - r.left : what == SM_CYSCREEN ? r.bottom - r.top : 0;
}
BOOL SystemParametersInfoW(UINT what, UINT, void* out, UINT) {
    if (what == SPI_GETMENUSHOWDELAY) { *static_cast<DWORD*>(out) = 400; return TRUE; }
    if (what == SPI_GETCLIENTAREAANIMATION) {
        gboolean on = TRUE;
        if (HaveDisplay()) g_object_get(gtk_settings_get_default(), "gtk-enable-animations", &on, nullptr);
        *static_cast<BOOL*>(out) = on;
        return TRUE;
    }
    return FALSE;
}

// ---- monitors ----

HMONITOR MonitorFromPoint(POINT p, DWORD flags) {
    const auto& s = Screens();
    for (size_t i = 0; i < s.size(); ++i) if (PtInRect(&s[i].at, p)) return Handle(i);
    return flags == MONITOR_DEFAULTTONULL ? nullptr : Handle(0);
}
HMONITOR MonitorFromRect(const RECT* r, DWORD flags) { return MonitorFromPoint({(r->left + r->right) / 2, (r->top + r->bottom) / 2}, flags); }
HMONITOR MonitorFromWindow(HWND h, DWORD flags) { return h && IsWindow(h) ? MonitorFromRect(&h->at, flags) : Handle(0); }
BOOL GetMonitorInfoW(HMONITOR m, MONITORINFO* i) {
    if (!m) return FALSE;
    const Screen& s = Of(m);
    i->rcMonitor = i->rcWork = s.at;
    i->dwFlags = m == Handle(0) ? MONITORINFOF_PRIMARY : 0;
    if (i->cbSize == sizeof(MONITORINFOEXW)) wcscpy_s(static_cast<MONITORINFOEXW*>(i)->szDevice, s.name.c_str());
    return TRUE;
}
BOOL EnumDisplayMonitors(HDC, const RECT*, BOOL (*each)(HMONITOR, HDC, RECT*, LPARAM), LPARAM param) {
    for (size_t i = 0; i < Screens().size(); ++i) {
        RECT r = Screens()[i].at;
        if (!each(Handle(i), nullptr, &r, param)) break;
    }
    return TRUE;
}
BOOL EnumDisplaySettingsW(const wchar_t* device, DWORD, DEVMODEW* m) {
    for (const Screen& s : Screens())
        if (!device || s.name == device) {
            m->dmPelsWidth = static_cast<DWORD>(s.at.right - s.at.left), m->dmPelsHeight = static_cast<DWORD>(s.at.bottom - s.at.top);
            m->dmDisplayFrequency = static_cast<DWORD>((s.mhz + 500) / 1000);
            return TRUE;
        }
    return FALSE;
}
HRESULT GetDpiForMonitor(HMONITOR m, MONITOR_DPI_TYPE, UINT* x, UINT* y) {
    *x = *y = static_cast<UINT>(std::lround(96 * Of(m).scale));
    return S_OK;
}
UINT GetDpiForWindow(HWND h) { return static_cast<UINT>(std::lround(96 * h->scale)); }

// ---- the clipboard, and picking a folder: GTK answers later, these wait for it ----

BOOL OpenClipboard(HWND) { return HaveDisplay(); }
BOOL CloseClipboard() { return TRUE; }
BOOL EmptyClipboard() { return TRUE; }
size_t GlobalSize(HGLOBAL h) { return h ? (::wcslen(static_cast<const wchar_t*>(h)) + 1) * sizeof(wchar_t) : 0; }
HANDLE SetClipboardData(UINT format, HANDLE data) {
    if (format == CF_UNICODETEXT) gdk_clipboard_set_text(gdk_display_get_clipboard(gdk_display_get_default()), NarrowUtf8(static_cast<const wchar_t*>(data)).c_str());
    if (format == CF_HDROP) {
        const auto* d = static_cast<const DROPFILES*>(data);
        std::string path = NarrowUtf8(reinterpret_cast<const wchar_t*>(static_cast<const char*>(data) + d->pFiles));
        std::replace(path.begin(), path.end(), '\\', '/');
        GFile* f = g_file_new_for_path(path.c_str());
        GSList* one = g_slist_prepend(nullptr, f);
        GdkFileList* list = gdk_file_list_new_from_list(one);
        gdk_clipboard_set(gdk_display_get_clipboard(gdk_display_get_default()), GDK_TYPE_FILE_LIST, list);
        g_boxed_free(GDK_TYPE_FILE_LIST, list);
        g_slist_free(one);
        g_object_unref(f);
    }
    std::free(data);  // the clipboard owns it from here
    return Handle(0);  // anything but null: it worked
}
BOOL IsClipboardFormatAvailable(UINT format) {
    return format == CF_UNICODETEXT && HaveDisplay() &&
           gdk_content_formats_contain_gtype(gdk_clipboard_get_formats(gdk_display_get_clipboard(gdk_display_get_default())), G_TYPE_STRING);
}
HANDLE GetClipboardData(UINT format) {
    if (!IsClipboardFormatAvailable(format)) return nullptr;
    struct Wait { bool done = false; std::string text; };
    auto* w = new std::shared_ptr<Wait>(std::make_shared<Wait>());
    const std::shared_ptr<Wait> wait = *w;
    gdk_clipboard_read_text_async(gdk_display_get_clipboard(gdk_display_get_default()), nullptr, [](GObject* o, GAsyncResult* r, gpointer p) {
        auto* held = static_cast<std::shared_ptr<Wait>*>(p);
        if (char* t = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(o), r, nullptr)) { (*held)->text = t; g_free(t); }
        (*held)->done = true;
        delete held;
    }, w);
    for (const int64_t end = ombra::QpcNow() + 1'000'000'000; !wait->done && ombra::QpcNow() < end;)
        if (!g_main_context_iteration(nullptr, FALSE)) ::Sleep(2);
    static std::wstring text;  // valid until the next read, longer than the caller's OpenClipboard
    text = WideFromUtf8(wait->text);
    return wait->done ? text.data() : nullptr;
}

std::wstring ShellPickFolder(HWND owner, const std::wstring& start) {
    if (!HaveDisplay()) return L"";
    GtkFileDialog* dialog = gtk_file_dialog_new();
    std::string from = NarrowUtf8(start);
    std::replace(from.begin(), from.end(), '\\', '/');
    while (!from.empty() && !g_file_test(from.c_str(), G_FILE_TEST_IS_DIR)) from.erase(from.find_last_of('/') == std::string::npos ? 0 : from.find_last_of('/'));
    if (!from.empty()) {
        GFile* f = g_file_new_for_path(from.c_str());
        gtk_file_dialog_set_initial_folder(dialog, f);
        g_object_unref(f);
    }
    // The overlay is above every window and holds the keyboard: it steps aside for the dialog.
    const bool hide = owner && IsWindowVisible(owner) && owner->window;
    if (hide) gtk_widget_set_visible(owner->window, FALSE);
    struct Wait { bool done = false; std::string path; } wait;
    gtk_file_dialog_select_folder(dialog, nullptr, nullptr, [](GObject* o, GAsyncResult* r, gpointer p) {
        auto* w = static_cast<Wait*>(p);
        if (GFile* f = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(o), r, nullptr)) {
            if (char* path = g_file_get_path(f)) { w->path = path; g_free(path); }
            g_object_unref(f);
        }
        w->done = true;
    }, &wait);
    while (!wait.done) g_main_context_iteration(nullptr, TRUE);
    g_object_unref(dialog);
    if (hide) gtk_window_present(GTK_WINDOW(owner->window));
    return WideFromUtf8(wait.path);
}

BOOL SetKeyboardState(const BYTE* keys) {  // the test driver's
    g_down.clear();
    for (int vk = 1; vk < 256; ++vk) if (keys[vk] & 0x80) g_down.insert(vk);
    return TRUE;
}
