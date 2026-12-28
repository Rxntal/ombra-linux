#include "ombra_gfx.h"

#include <fontconfig/fontconfig.h>
#include <librsvg/rsvg.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

namespace {

std::string Utf8(const std::wstring& s) {
    std::string out;
    out.reserve(s.size());
    for (const wchar_t ch : s) {
        const auto c = static_cast<uint32_t>(ch);
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xC0 | c >> 6); out += static_cast<char>(0x80 | (c & 63)); }
        else if (c >= 0xD800 && c < 0xE000) out += "\xEF\xBF\xBD";
        else if (c < 0x10000) { out += static_cast<char>(0xE0 | c >> 12); out += static_cast<char>(0x80 | (c >> 6 & 63)); out += static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x110000) {
            out += static_cast<char>(0xF0 | c >> 18); out += static_cast<char>(0x80 | (c >> 12 & 63));
            out += static_cast<char>(0x80 | (c >> 6 & 63)); out += static_cast<char>(0x80 | (c & 63));
        } else out += "\xEF\xBF\xBD";
    }
    return out;
}

void RoundedPath(cairo_t* cr, const D2D1_RECT_F& r, double rx, double ry) {
    const double w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    rx = std::clamp(rx, 0.0, w / 2);
    ry = std::clamp(ry, 0.0, h / 2);
    if (rx <= 0 || ry <= 0) return cairo_rectangle(cr, r.left, r.top, w, h);
    constexpr double k = 0.5522847498;  // a quarter circle as a Bezier
    const double x0 = r.left, y0 = r.top, x1 = r.right, y1 = r.bottom, kx = rx * (1 - k), ky = ry * (1 - k);
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x0 + rx, y0);
    cairo_line_to(cr, x1 - rx, y0);
    cairo_curve_to(cr, x1 - kx, y0, x1, y0 + ky, x1, y0 + ry);
    cairo_line_to(cr, x1, y1 - ry);
    cairo_curve_to(cr, x1, y1 - ky, x1 - kx, y1, x1 - rx, y1);
    cairo_line_to(cr, x0 + rx, y1);
    cairo_curve_to(cr, x0 + kx, y1, x0, y1 - ky, x0, y1 - ry);
    cairo_line_to(cr, x0, y0 + ry);
    cairo_curve_to(cr, x0, y0 + ky, x0 + kx, y0, x0 + rx, y0);
    cairo_close_path(cr);
}
void EllipsePath(cairo_t* cr, const D2D1_ELLIPSE& e) {
    RoundedPath(cr, {e.point.x - e.radiusX, e.point.y - e.radiusY, e.point.x + e.radiusX, e.point.y + e.radiusY}, e.radiusX, e.radiusY);
}

cairo_matrix_t Matrix(const D2D1_MATRIX_3X2_F& m) {
    cairo_matrix_t c;
    cairo_matrix_init(&c, m._11, m._12, m._21, m._22, m._31, m._32);
    return c;
}

// A scratch context, for measuring paths.
cairo_t* Scratch() {
    static thread_local cairo_t* cr = [] {
        cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
        cairo_t*         c = cairo_create(s);
        cairo_surface_destroy(s);
        return c;
    }();
    cairo_new_path(cr);
    return cr;
}

// One pass of a box blur along `n` samples `step` bytes apart.
void Box(uint8_t* p, int n, int step, int radius, std::vector<uint8_t>& line) {
    line.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) line[static_cast<size_t>(i)] = p[i * step];
    const int width = 2 * radius + 1;
    int       sum = 0;
    for (int i = 0; i <= radius && i < n; ++i) sum += line[static_cast<size_t>(i)];
    for (int i = 0; i < n; ++i) {
        p[i * step] = static_cast<uint8_t>((sum + radius) / width);
        if (i + radius + 1 < n) sum += line[static_cast<size_t>(i + radius + 1)];
        if (i - radius >= 0) sum -= line[static_cast<size_t>(i - radius)];
    }
}

}  // namespace

// ---- bitmaps and brushes ---------------------------------------------------------------------------

void ID2D1Resource::GetFactory(ID2D1Factory** out) const { *out = new ID2D1Factory1; }

D2D1_SIZE_U ID2D1Bitmap::GetPixelSize() const {
    return {static_cast<UINT32>(cairo_image_surface_get_width(surface)), static_cast<UINT32>(cairo_image_surface_get_height(surface))};
}
D2D1_SIZE_F ID2D1Bitmap::GetSize() const {
    const D2D1_SIZE_U s = GetPixelSize();
    return {static_cast<float>(s.width), static_cast<float>(s.height)};
}
HRESULT ID2D1Bitmap::CopyFromMemory(const D2D1_RECT_U* at, const void* data, UINT32 pitch) {
    const D2D1_SIZE_U size = GetPixelSize();
    const D2D1_RECT_U r = at ? *at : D2D1_RECT_U{0, 0, size.width, size.height};
    if (r.right > size.width || r.bottom > size.height || r.left > r.right || r.top > r.bottom) return E_INVALIDARG;
    cairo_surface_flush(surface);
    uint8_t* const to = cairo_image_surface_get_data(surface);
    const auto     stride = static_cast<size_t>(cairo_image_surface_get_stride(surface));
    for (UINT32 y = r.top; y < r.bottom; ++y)
        std::memcpy(to + y * stride + r.left * 4, static_cast<const uint8_t*>(data) + static_cast<size_t>(y - r.top) * pitch, (r.right - r.left) * size_t{4});
    cairo_surface_mark_dirty(surface);
    return S_OK;
}

void ID2D1SolidColorBrush::Use(cairo_t* cr, float extra) const {
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a * opacity * extra);
}
void ID2D1LinearGradientBrush::Use(cairo_t* cr, float extra) const {
    cairo_pattern_t* p = cairo_pattern_create_linear(line.startPoint.x, line.startPoint.y, line.endPoint.x, line.endPoint.y);
    for (const auto& s : stops) cairo_pattern_add_color_stop_rgba(p, s.position, s.color.r, s.color.g, s.color.b, s.color.a * opacity * extra);
    cairo_matrix_t m = Matrix(transform);
    if (cairo_matrix_invert(&m) == CAIRO_STATUS_SUCCESS) cairo_pattern_set_matrix(p, &m);
    cairo_set_source(cr, p);
    cairo_pattern_destroy(p);
}
void ID2D1BitmapBrush::Use(cairo_t* cr, float) const {
    cairo_pattern_t* p = cairo_pattern_create_for_surface(bitmap->surface);
    cairo_pattern_set_extend(p, CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(p, CAIRO_FILTER_GOOD);
    cairo_matrix_t m = Matrix(transform);
    if (cairo_matrix_invert(&m) == CAIRO_STATUS_SUCCESS) cairo_pattern_set_matrix(p, &m);
    cairo_set_source(cr, p);
    cairo_pattern_destroy(p);
}

// ---- geometry --------------------------------------------------------------------------------------

void ID2D1Geometry::Clip(cairo_t* cr) const {
    cairo_new_path(cr);
    Path(cr);
    cairo_set_fill_rule(cr, EvenOdd() ? CAIRO_FILL_RULE_EVEN_ODD : CAIRO_FILL_RULE_WINDING);
    cairo_clip(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
}
void ID2D1Geometry::Fill(cairo_t* cr) const {
    cairo_new_path(cr);
    Path(cr);
    cairo_set_fill_rule(cr, EvenOdd() ? CAIRO_FILL_RULE_EVEN_ODD : CAIRO_FILL_RULE_WINDING);
    cairo_fill(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
}
HRESULT ID2D1Geometry::CombineWithGeometry(ID2D1Geometry* with, D2D1_COMBINE_MODE mode, const D2D1_MATRIX_3X2_F*, ID2D1GeometrySink* sink) const {
    if (mode != D2D1_COMBINE_MODE_INTERSECT && mode != D2D1_COMBINE_MODE_EXCLUDE) return E_NOTIMPL;
    sink->path->left  = const_cast<ID2D1Geometry*>(this);
    sink->path->right = with;
    sink->path->mode  = mode;
    return S_OK;
}
HRESULT ID2D1Geometry::GetBounds(const D2D1_MATRIX_3X2_F* m, D2D1_RECT_F* out) const {
    cairo_t* cr = Scratch();
    cairo_save(cr);
    if (m) { const cairo_matrix_t c = Matrix(*m); cairo_set_matrix(cr, &c); }
    Path(cr);
    cairo_identity_matrix(cr);
    double a, b, c, d;
    cairo_path_extents(cr, &a, &b, &c, &d);
    cairo_restore(cr);
    *out = {static_cast<float>(a), static_cast<float>(b), static_cast<float>(c), static_cast<float>(d)};
    return S_OK;
}
HRESULT ID2D1Geometry::FillContainsPoint(D2D1_POINT_2F pt, const D2D1_MATRIX_3X2_F*, BOOL* in) const {
    cairo_t* cr = Scratch();
    Path(cr);
    cairo_set_fill_rule(cr, EvenOdd() ? CAIRO_FILL_RULE_EVEN_ODD : CAIRO_FILL_RULE_WINDING);
    *in = cairo_in_fill(cr, pt.x, pt.y);
    return S_OK;
}
void ID2D1RectangleGeometry::Path(cairo_t* cr) const { cairo_rectangle(cr, r.left, r.top, r.right - r.left, r.bottom - r.top); }
void ID2D1RoundedRectangleGeometry::Path(cairo_t* cr) const { RoundedPath(cr, r.rect, r.radiusX, r.radiusY); }
void ID2D1EllipseGeometry::Path(cairo_t* cr) const { EllipsePath(cr, e); }

HRESULT ID2D1PathGeometry::Open(ID2D1GeometrySink** out) {
    *out = new ID2D1GeometrySink;
    (*out)->path = this;
    return S_OK;
}
void ID2D1PathGeometry::Path(cairo_t* cr) const {
    if (left) return left->Path(cr);  // its bounds, near enough: only Fill and Clip are exact
    for (const Step& s : steps) {
        switch (s.kind) {
            case Step::Move:   cairo_move_to(cr, s.a.x, s.a.y); break;
            case Step::LineTo: cairo_line_to(cr, s.a.x, s.a.y); break;
            case Step::Curve:  cairo_curve_to(cr, s.a.x, s.a.y, s.b.x, s.b.y, s.c.x, s.c.y); break;
            case Step::Shut:   cairo_close_path(cr); break;
        }
    }
}
void ID2D1PathGeometry::Clip(cairo_t* cr) const {
    if (!left) return ID2D1Geometry::Clip(cr);
    left->Clip(cr);
    if (mode == D2D1_COMBINE_MODE_INTERSECT) return right->Clip(cr);
    cairo_new_path(cr);
    cairo_rectangle(cr, -1e5, -1e5, 2e5, 2e5);
    right->Path(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_clip(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
}
void ID2D1PathGeometry::Fill(cairo_t* cr) const {
    if (!left) return ID2D1Geometry::Fill(cr);
    cairo_save(cr);
    Clip(cr);
    cairo_paint(cr);
    cairo_restore(cr);
}
void ID2D1GeometrySink::BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN) {
    path->steps.push_back({ID2D1PathGeometry::Step::Move, p, {}, {}});
    at = start = p;
}
void ID2D1GeometrySink::AddLine(D2D1_POINT_2F p) {
    path->steps.push_back({ID2D1PathGeometry::Step::LineTo, p, {}, {}});
    at = p;
}
void ID2D1GeometrySink::AddBezier(const D2D1_BEZIER_SEGMENT& b) {
    path->steps.push_back({ID2D1PathGeometry::Step::Curve, b.point1, b.point2, b.point3});
    at = b.point3;
}
// An SVG-style endpoint arc, unrotated, in quarter-turn Beziers.
void ID2D1GeometrySink::AddArc(const D2D1_ARC_SEGMENT& a) {
    double rx = std::abs(a.size.width), ry = std::abs(a.size.height);
    if (rx <= 0 || ry <= 0 || (at.x == a.point.x && at.y == a.point.y)) return AddLine(a.point);
    const double x1 = (at.x - a.point.x) / 2.0, y1 = (at.y - a.point.y) / 2.0;
    const double fit = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (fit > 1) { rx *= std::sqrt(fit); ry *= std::sqrt(fit); }
    const bool   large = a.arcSize == D2D1_ARC_SIZE_LARGE, cw = a.sweepDirection == D2D1_SWEEP_DIRECTION_CLOCKWISE;
    const double down = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    const double k = (large == cw ? -1.0 : 1.0) * std::sqrt(std::max(0.0, (rx * rx * ry * ry - down) / down));
    const double cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx;
    const double cx = cx1 + (at.x + a.point.x) / 2.0, cy = cy1 + (at.y + a.point.y) / 2.0;
    const double from = std::atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
    double       sweep = std::atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx) - from;
    if (cw && sweep < 0) sweep += 2 * M_PI;
    if (!cw && sweep > 0) sweep -= 2 * M_PI;
    const int    n = std::max(1, static_cast<int>(std::ceil(std::abs(sweep) / (M_PI / 2) - 1e-6)));
    const double d = sweep / n, h = 4.0 / 3.0 * std::tan(d / 4);
    const auto   pt = [&](double x, double y) { return D2D1_POINT_2F{static_cast<float>(cx + rx * x), static_cast<float>(cy + ry * y)}; };
    for (int i = 0; i < n; ++i) {
        const double t0 = from + i * d, t1 = t0 + d;
        AddBezier({pt(std::cos(t0) - h * std::sin(t0), std::sin(t0) + h * std::cos(t0)), pt(std::cos(t1) + h * std::sin(t1), std::sin(t1) - h * std::cos(t1)),
                   i == n - 1 ? a.point : pt(std::cos(t1), std::sin(t1))});
    }
}
void ID2D1GeometrySink::EndFigure(D2D1_FIGURE_END e) {
    if (e == D2D1_FIGURE_END_CLOSED) path->steps.push_back({ID2D1PathGeometry::Step::Shut, {}, {}, {}});
}

HRESULT ID2D1Factory::CreateRectangleGeometry(const D2D1_RECT_F& r, ID2D1RectangleGeometry** out) { *out = new ID2D1RectangleGeometry; (*out)->r = r; return S_OK; }
HRESULT ID2D1Factory::CreateRoundedRectangleGeometry(const D2D1_ROUNDED_RECT& r, ID2D1RoundedRectangleGeometry** out) { *out = new ID2D1RoundedRectangleGeometry; (*out)->r = r; return S_OK; }
HRESULT ID2D1Factory::CreateEllipseGeometry(const D2D1_ELLIPSE& e, ID2D1EllipseGeometry** out) { *out = new ID2D1EllipseGeometry; (*out)->e = e; return S_OK; }
HRESULT ID2D1Factory::CreateGeometryGroup(D2D1_FILL_MODE m, ID2D1Geometry** parts, UINT32 n, ID2D1GeometryGroup** out) {
    *out = new ID2D1GeometryGroup;
    (*out)->even_odd = m == D2D1_FILL_MODE_ALTERNATE;
    for (UINT32 i = 0; i < n; ++i) (*out)->parts.emplace_back(parts[i]);
    return S_OK;
}
HRESULT ID2D1Factory::CreateStrokeStyle(const D2D1_STROKE_STYLE_PROPERTIES& p, const float* dashes, UINT32 n, ID2D1StrokeStyle** out) {
    *out = new ID2D1StrokeStyle;
    (*out)->props = p;
    if (dashes) (*out)->dashes.assign(dashes, dashes + n);
    return S_OK;
}
HRESULT D2D1CreateFactory(D2D1_FACTORY_TYPE, REFIID iid, const D2D1_FACTORY_OPTIONS*, void** out) {
    ComPtr<ID2D1Factory1> f;
    f.Attach(new ID2D1Factory1);
    return f->QueryInterface(iid, out);
}

// ---- text ------------------------------------------------------------------------------------------

struct TextShape {
    PangoLayout*     layout = nullptr;
    std::string      utf8;
    std::vector<int> byte_at;  // of each character, and the end
    float            y = 0;    // of the first line in the box
    float            x = 0;    // Pango's origin in the box, for a line it doesn't align itself
    ~TextShape() { if (layout) g_object_unref(layout); }
    TextShape() = default;
    TextShape(const TextShape&) = delete;
    TextShape& operator=(const TextShape&) = delete;
    UINT32 CharAt(int byte) const { return static_cast<UINT32>(std::lower_bound(byte_at.begin(), byte_at.end(), byte) - byte_at.begin()); }
};

namespace {

PangoContext* TextContext() {
    static thread_local PangoContext* ctx = [] {
        PangoFontMap* map = pango_cairo_font_map_new();
        PangoContext* c = pango_font_map_create_context(map);
        g_object_unref(map);
        // Glyphs where the outlines say, as DirectWrite without grid fitting.
        cairo_font_options_t* o = cairo_font_options_create();
        cairo_font_options_set_hint_style(o, CAIRO_HINT_STYLE_NONE);
        cairo_font_options_set_hint_metrics(o, CAIRO_HINT_METRICS_OFF);
        cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
        pango_cairo_context_set_font_options(c, o);
        cairo_font_options_destroy(o);
        pango_context_set_round_glyph_positions(c, FALSE);
        return c;
    }();
    return ctx;
}

std::string FamilyFor(const std::wstring& family) {
    if (family.starts_with(L"Segoe UI")) return "system-ui, sans-serif";
    if (family.starts_with(L"Cascadia")) return "monospace";
    return Utf8(family) + ", sans-serif";
}

std::shared_ptr<TextShape> Shape(const std::wstring& text, const IDWriteTextFormat& f, float w, float h, bool tabular) {
    static thread_local std::unordered_map<std::string, std::shared_ptr<TextShape>> cache;
    auto s = std::make_shared<TextShape>();
    s->utf8 = Utf8(text);
    char key[160];
    std::snprintf(key, sizeof(key), "%g|%d|%d|%d|%d|%d|%g|%g|%d|", static_cast<double>(f.size), f.weight, f.align, f.valign, f.wrap, f.trimming.granularity,
                  static_cast<double>(w), static_cast<double>(h), tabular);
    const std::string id = key + Utf8(f.family) + "|" + s->utf8;
    if (const auto it = cache.find(id); it != cache.end()) return it->second;
    if (cache.size() > 3000) cache.clear();

    int at = 0;
    for (const wchar_t ch : text) {
        s->byte_at.push_back(at);
        const auto c = static_cast<uint32_t>(ch);
        at += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 || c >= 0x110000 ? 3 : 4;
    }
    s->byte_at.push_back(at);

    PangoLayout* l = s->layout = pango_layout_new(TextContext());
    PangoFontDescription* d = pango_font_description_new();
    pango_font_description_set_family(d, FamilyFor(f.family).c_str());
    pango_font_description_set_weight(d, static_cast<PangoWeight>(f.weight));
    pango_font_description_set_absolute_size(d, static_cast<double>(f.size) * PANGO_SCALE);
    pango_layout_set_font_description(l, d);
    pango_font_description_free(d);
    pango_layout_set_text(l, s->utf8.c_str(), static_cast<int>(s->utf8.size()));
    PangoAttrList* attrs = pango_attr_list_new();
    if (tabular) pango_attr_list_insert(attrs, pango_attr_font_features_new("tnum=1"));
    pango_attr_list_insert(attrs, pango_attr_insert_hyphens_new(FALSE));
    pango_layout_set_attributes(l, attrs);
    pango_attr_list_unref(attrs);

    const bool wraps = f.wrap != DWRITE_WORD_WRAPPING_NO_WRAP, trims = f.trimming.granularity != DWRITE_TRIMMING_GRANULARITY_NONE;
    const PangoAlignment align = f.align == DWRITE_TEXT_ALIGNMENT_CENTER ? PANGO_ALIGN_CENTER : f.align == DWRITE_TEXT_ALIGNMENT_TRAILING ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT;
    pango_layout_set_alignment(l, align);
    const bool boxed = w < 1e5f && w >= 0;  // Pango's units overflow past a few hundred thousand pixels
    int tw = 0, th = 0;
    if (boxed && (wraps || trims)) {
        // Rounded up: text measured to fit must not wrap or be cut for a fraction of a unit.
        pango_layout_set_width(l, static_cast<int>(std::ceil(static_cast<double>(w) * PANGO_SCALE)) + PANGO_SCALE / 16);
        if (wraps) pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
        if (trims) {
            pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
            if (wraps) {  // as many lines as the box has room for
                pango_layout_set_height(l, static_cast<int>(std::min(h, 1e5f) * PANGO_SCALE));
            } else {
                pango_layout_set_single_paragraph_mode(l, TRUE);
            }
        }
    } else if (boxed) {
        pango_layout_get_size(l, &tw, &th);
        const float room = w - static_cast<float>(tw) / PANGO_SCALE;
        s->x = align == PANGO_ALIGN_CENTER ? room / 2 : align == PANGO_ALIGN_RIGHT ? room : 0;
        if (pango_layout_get_line_count(l) > 1) {  // lines of their own: align each in the text's own width
            pango_layout_set_width(l, tw);
        }
    }
    pango_layout_get_size(l, &tw, &th);
    if (h < 1e5f && f.valign != DWRITE_PARAGRAPH_ALIGNMENT_NEAR) {
        const float room = h - static_cast<float>(th) / PANGO_SCALE;
        s->y = f.valign == DWRITE_PARAGRAPH_ALIGNMENT_CENTER ? room / 2 : room;
    }
    cache.emplace(id, s);
    return s;
}

}  // namespace

const TextShape& IDWriteTextLayout::Shape() const {
    if (!shape) shape = ::Shape(text, *this, max_w, max_h, tabular);
    return *shape;
}
HRESULT IDWriteTextLayout::GetMetrics(DWRITE_TEXT_METRICS* m) const {
    const TextShape& s = Shape();
    PangoRectangle   r;
    pango_layout_get_extents(s.layout, nullptr, &r);
    *m = {};
    m->left = s.x + static_cast<float>(r.x) / PANGO_SCALE;
    m->top  = s.y;
    m->width = m->widthIncludingTrailingWhitespace = static_cast<float>(r.width) / PANGO_SCALE;
    if (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) {  // width leaves the trailing blanks out
        const std::wstring bare = text.substr(0, text.find_last_not_of(L" \t") + 1);
        if (pango_layout_get_line_count(s.layout) == 1) {
            int w = 0;
            pango_layout_get_size(::Shape(bare, *this, max_w, max_h, tabular)->layout, &w, nullptr);
            m->width = static_cast<float>(w) / PANGO_SCALE;
        }
    }
    m->height = static_cast<float>(r.height) / PANGO_SCALE;
    m->layoutWidth = max_w;
    m->layoutHeight = max_h;
    m->lineCount = static_cast<UINT32>(pango_layout_get_line_count(s.layout));
    return S_OK;
}
HRESULT IDWriteTextLayout::GetLineMetrics(DWRITE_LINE_METRICS* m, UINT32 max, UINT32* count) const {
    const TextShape& s = Shape();
    *count = static_cast<UINT32>(pango_layout_get_line_count(s.layout));
    if (*count > max) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    PangoLayoutIter* it = pango_layout_get_iter(s.layout);
    UINT32           i = 0;
    do {
        PangoLayoutLine* line = pango_layout_iter_get_line_readonly(it);
        PangoRectangle         r;
        pango_layout_iter_get_line_extents(it, nullptr, &r);
        const int start = pango_layout_line_get_start_index(line), len = pango_layout_line_get_length(line);
        m[i] = {};
        const UINT32 a = s.CharAt(start), b = s.CharAt(start + len);
        UINT32       next = b;
        while (next < text.size() && (text[next] == L'\n' || text[next] == L'\r')) { ++next; if (text[next - 1] == L'\n') break; }
        m[i].length = next - a;
        m[i].newlineLength = next - b;
        m[i].trailingWhitespaceLength = next - b;
        for (UINT32 k = b; k > a && (text[k - 1] == L' ' || text[k - 1] == L'\t'); --k) ++m[i].trailingWhitespaceLength;
        m[i].height   = static_cast<float>(r.height) / PANGO_SCALE;
        m[i].baseline = static_cast<float>(pango_layout_iter_get_baseline(it) - r.y) / PANGO_SCALE;
        ++i;
    } while (pango_layout_iter_next_line(it) && i < max);
    pango_layout_iter_free(it);
    return S_OK;
}
HRESULT IDWriteTextLayout::HitTestTextPosition(UINT32 pos, BOOL trailing, float* x, float* y, DWRITE_HIT_TEST_METRICS* m) const {
    const TextShape& s = Shape();
    const auto       n = static_cast<UINT32>(text.size());
    pos = std::min(pos, n);
    const UINT32   edge = std::min(n, pos + (trailing ? 1u : 0u));
    PangoRectangle r;
    pango_layout_index_to_pos(s.layout, s.byte_at[pos], &r);
    PangoRectangle e;
    pango_layout_index_to_pos(s.layout, s.byte_at[edge], &e);
    *x = s.x + static_cast<float>(e.x) / PANGO_SCALE;
    *y = s.y + static_cast<float>(e.y) / PANGO_SCALE;
    if (m) {
        *m = {};
        m->textPosition = pos;
        m->length = pos < n ? 1 : 0;
        m->left   = s.x + static_cast<float>(std::min(r.x, r.x + r.width)) / PANGO_SCALE;
        m->top    = s.y + static_cast<float>(r.y) / PANGO_SCALE;
        m->width  = static_cast<float>(std::abs(r.width)) / PANGO_SCALE;
        m->height = static_cast<float>(r.height) / PANGO_SCALE;
        m->isText = TRUE;
    }
    return S_OK;
}
HRESULT IDWriteTextLayout::HitTestPoint(float x, float y, BOOL* trailing, BOOL* inside, DWRITE_HIT_TEST_METRICS* m) const {
    const TextShape& s = Shape();
    int  index = 0, after = 0;
    const gboolean in = pango_layout_xy_to_index(s.layout, static_cast<int>((x - s.x) * PANGO_SCALE), static_cast<int>((y - s.y) * PANGO_SCALE), &index, &after);
    if (trailing) *trailing = after > 0;
    if (inside) *inside = in;
    float px, py;
    return HitTestTextPosition(s.CharAt(index), FALSE, &px, &py, m);
}
HRESULT IDWriteTextLayout::HitTestTextRange(UINT32 pos, UINT32 len, float ox, float oy, DWRITE_HIT_TEST_METRICS* m, UINT32 max, UINT32* count) const {
    const TextShape& s = Shape();
    const auto       n = static_cast<UINT32>(text.size());
    const UINT32     a = std::min(pos, n), b = std::min(n, a + len);
    *count = 0;
    PangoLayoutIter* it = pango_layout_get_iter(s.layout);
    do {
        PangoLayoutLine* line = pango_layout_iter_get_line_readonly(it);
        PangoRectangle   r;
        pango_layout_iter_get_line_extents(it, nullptr, &r);
        const int from = std::max(s.byte_at[a], pango_layout_line_get_start_index(line));
        const int to   = std::min(s.byte_at[b], pango_layout_line_get_start_index(line) + pango_layout_line_get_length(line));
        if (from >= to) continue;
        int x0 = 0, x1 = 0;
        pango_layout_line_index_to_x(line, from, FALSE, &x0);
        pango_layout_line_index_to_x(line, to, FALSE, &x1);
        if (*count < max && m) {
            DWRITE_HIT_TEST_METRICS& h = m[*count];
            h = {};
            h.textPosition = s.CharAt(from);
            h.length = s.CharAt(to) - h.textPosition;
            h.left   = ox + s.x + static_cast<float>(r.x + std::min(x0, x1)) / PANGO_SCALE;
            h.top    = oy + s.y + static_cast<float>(r.y) / PANGO_SCALE;
            h.width  = static_cast<float>(std::abs(x1 - x0)) / PANGO_SCALE;
            h.height = static_cast<float>(r.height) / PANGO_SCALE;
            h.isText = TRUE;
        }
        ++*count;
    } while (pango_layout_iter_next_line(it));
    pango_layout_iter_free(it);
    return *count > max ? HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) : S_OK;
}

HRESULT IDWriteTextFormat::GetFontCollection(IDWriteFontCollection** out) const {
    *out = fonts ? fonts.Get() : new IDWriteFontCollection;
    if (fonts) (*out)->AddRef();
    return S_OK;
}
HRESULT IDWriteTextFormat::GetFontFamilyName(wchar_t* out, UINT32 n) const {
    if (family.size() + 1 > n) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    wcscpy(out, family.c_str());
    return S_OK;
}
HRESULT IDWriteFontCollection::FindFamilyName(const wchar_t* name, UINT32* index, BOOL* exists) {
    auto it = std::find(families.begin(), families.end(), name);
    if (it == families.end()) it = families.insert(families.end(), name);
    *index = static_cast<UINT32>(it - families.begin());
    *exists = TRUE;
    return S_OK;
}
HRESULT IDWriteFontCollection::GetFontFamily(UINT32 index, IDWriteFontFamily** out) {
    if (index >= families.size()) return E_INVALIDARG;
    *out = new IDWriteFontFamily;
    (*out)->family = families[index];
    return S_OK;
}
HRESULT IDWriteFontFamily::GetFirstMatchingFont(DWRITE_FONT_WEIGHT w, DWRITE_FONT_STRETCH, DWRITE_FONT_STYLE, IDWriteFont** out) {
    *out = new IDWriteFont;
    (*out)->family = family;
    (*out)->weight = w;
    return S_OK;
}
void IDWriteFont::GetMetrics(DWRITE_FONT_METRICS* m) const {
    *m = {};
    // The capitals' height from an H's own outline.
    IDWriteTextFormat f;
    f.family = family;
    f.weight = static_cast<DWRITE_FONT_WEIGHT>(weight);
    f.size   = 1000;
    f.wrap   = DWRITE_WORD_WRAPPING_NO_WRAP;
    const auto     s = Shape(L"H", f, 1e6f, 1e6f, false);
    PangoRectangle ink, box;
    pango_layout_get_extents(s->layout, &ink, &box);
    m->designUnitsPerEm = 1000;
    m->capHeight = static_cast<uint16_t>(ink.height / PANGO_SCALE);
    m->ascent    = static_cast<uint16_t>(pango_layout_get_baseline(s->layout) / PANGO_SCALE);
    m->descent   = static_cast<uint16_t>(box.height / PANGO_SCALE - m->ascent);
}
HRESULT IDWriteFactory::CreateTextFormat(const wchar_t* family, IDWriteFontCollection* fonts, DWRITE_FONT_WEIGHT w, DWRITE_FONT_STYLE, DWRITE_FONT_STRETCH, float size,
                                         const wchar_t*, IDWriteTextFormat** out) {
    *out = new IDWriteTextFormat;
    (*out)->family = family;
    (*out)->fonts  = fonts;
    (*out)->weight = w;
    (*out)->size   = size;
    return S_OK;
}
HRESULT IDWriteFactory::CreateTextLayout(const wchar_t* s, UINT32 n, IDWriteTextFormat* f, float w, float h, IDWriteTextLayout** out) {
    auto* l = new IDWriteTextLayout;
    l->family = f->family; l->fonts = f->fonts; l->weight = f->weight; l->size = f->size;
    l->align = f->align; l->valign = f->valign; l->wrap = f->wrap; l->trimming = f->trimming;
    l->text.assign(s, n);
    l->max_w = w;
    l->max_h = h;
    *out = l;
    return S_OK;
}
HRESULT DWriteCreateFactory(DWRITE_FACTORY_TYPE, REFIID iid, IUnknown** out) {
    static IDWriteFactory3* const shared = new IDWriteFactory3;  // one per process, never freed
    return shared->QueryInterface(iid, reinterpret_cast<void**>(out));
}

// ---- SVG icons -------------------------------------------------------------------------------------

IStream* SHCreateMemStream(const BYTE* data, UINT size) {
    auto* s = new IStream;
    s->data.assign(reinterpret_cast<const char*>(data), size);
    return s;
}
ID2D1SvgDocument::~ID2D1SvgDocument() { if (handle) g_object_unref(handle); }
void ID2D1SvgDocument::GetRoot(ID2D1SvgElement** out) { *out = new ID2D1SvgElement; (*out)->doc = this; }
HRESULT ID2D1SvgDocument::FindElementById(const wchar_t*, ID2D1SvgElement** out) {
    *out = nullptr;
    if (!has_dot) return E_FAIL;
    *out = new ID2D1SvgElement;
    (*out)->doc = this;
    (*out)->dot = true;
    return S_OK;
}
HRESULT ID2D1SvgElement::SetAttributeValue(const wchar_t* name, D2D1_SVG_ATTRIBUTE_STRING_TYPE, const wchar_t* value) {
    const std::wstring n = name;
    if (dot && n == L"fill") doc->dot_fill = Utf8(value);
    else if (!dot && n == L"stroke") doc->stroke = Utf8(value);
    return S_OK;
}
HRESULT ID2D1SvgElement::SetAttributeValue(const wchar_t* name, float value) {
    if (!dot && std::wstring(name) == L"opacity") doc->opacity = value;
    return S_OK;
}
HRESULT ID2D1DeviceContext5::CreateSvgDocument(IStream* xml, D2D1_SIZE_F, ID2D1SvgDocument** out) {
    GError*     e = nullptr;
    RsvgHandle* h = rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(xml->data.data()), xml->data.size(), &e);
    if (!h) {
        g_clear_error(&e);
        return E_FAIL;
    }
    *out = new ID2D1SvgDocument;
    (*out)->handle = h;
    (*out)->has_dot = rsvg_handle_has_sub(h, "#dot");
    return S_OK;
}
void ID2D1DeviceContext5::DrawSvgDocument(ID2D1SvgDocument* doc) {
    auto*             h = static_cast<RsvgHandle*>(doc->handle);
    const std::string css = "svg{stroke:" + doc->stroke + "}" + (doc->dot_fill.empty() ? "" : "#dot{fill:" + doc->dot_fill + "}");
    if (css != doc->styled) {
        rsvg_handle_set_stylesheet(h, reinterpret_cast<const guint8*>(css.data()), css.size(), nullptr);
        doc->styled = css;
    }
    cairo_t* cr = Pen();
    const RsvgRectangle view{0, 0, 24, 24};
    if (doc->opacity >= 0.999f) {
        rsvg_handle_render_document(h, cr, &view, nullptr);
        return;
    }
    cairo_save(cr);
    cairo_rectangle(cr, -2, -2, 28, 28);
    cairo_clip(cr);
    cairo_push_group(cr);
    rsvg_handle_render_document(h, cr, &view, nullptr);
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, doc->opacity);
    cairo_restore(cr);
}

// ---- drawing ---------------------------------------------------------------------------------------

ID2D1RenderTarget::~ID2D1RenderTarget() {
    if (cr_) cairo_destroy(cr_);
    for (const Left& l : left_) cairo_destroy(l.cr);
}

void ID2D1RenderTarget::Retarget(ID2D1Image* image) {
    if (image && image == target_.Get() && cr_) return;
    const auto back = std::find_if(left_.begin(), left_.end(), [&](const Left& l) { return l.target.Get() == image; });
    if (image && back != left_.end()) {
        if (cr_) cairo_destroy(cr_);
        target_ = back->target;
        cr_     = back->cr;
        layers_ = std::move(back->layers);
        for (auto it = back + 1; it != left_.end(); ++it) cairo_destroy(it->cr);
        left_.erase(back, left_.end());
        return;
    }
    if (cr_ && image) left_.push_back({target_, cr_, std::move(layers_)});
    else if (cr_) cairo_destroy(cr_);
    if (!image) {
        for (const Left& l : left_) cairo_destroy(l.cr);
        left_.clear();
    }
    cr_ = nullptr;
    layers_.clear();
    target_ = image;
    if (auto* b = dynamic_cast<ID2D1Bitmap*>(image)) cr_ = cairo_create(b->surface);
    else if (auto* l = dynamic_cast<ID2D1CommandList*>(image)) cr_ = cairo_create(l->recording);
}
cairo_t* ID2D1RenderTarget::Pen() {
    if (!cr_) {
        ComPtr<ID2D1Bitmap1> none;  // drawing without a target goes nowhere
        none.Attach(new ID2D1Bitmap1);
        none->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        Retarget(none.Get());
    }
    const cairo_matrix_t m = Matrix(transform_);
    cairo_set_matrix(cr_, &m);
    cairo_set_antialias(cr_, aa_ == D2D1_ANTIALIAS_MODE_ALIASED ? CAIRO_ANTIALIAS_NONE : CAIRO_ANTIALIAS_DEFAULT);
    cairo_new_path(cr_);
    return cr_;
}
D2D1_SIZE_F ID2D1RenderTarget::GetSize() const {
    const auto* b = dynamic_cast<const ID2D1Bitmap*>(target_.Get());
    return b ? b->GetSize() : D2D1_SIZE_F{0, 0};
}
void ID2D1RenderTarget::GetTextRenderingParams(IDWriteRenderingParams** p) const {
    *p = text_params_.Get();
    if (*p) (*p)->AddRef();
}
HRESULT ID2D1RenderTarget::EndDraw(void*, void*) {
    if (!cr_) return S_OK;
    if (const auto* b = dynamic_cast<const ID2D1Bitmap*>(target_.Get())) cairo_surface_flush(b->surface);
    return cairo_status(cr_) == CAIRO_STATUS_SUCCESS ? S_OK : E_FAIL;
}
void ID2D1RenderTarget::Clear(const D2D1_COLOR_F& c) {
    cairo_t* cr = Pen();
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
    cairo_paint(cr);
    cairo_restore(cr);
}
void ID2D1RenderTarget::Line(float w, ID2D1StrokeStyle* st) {
    cairo_set_line_width(cr_, w);
    static constexpr cairo_line_cap_t  caps[] = {CAIRO_LINE_CAP_BUTT, CAIRO_LINE_CAP_SQUARE, CAIRO_LINE_CAP_ROUND, CAIRO_LINE_CAP_ROUND};
    static constexpr cairo_line_join_t joins[] = {CAIRO_LINE_JOIN_MITER, CAIRO_LINE_JOIN_BEVEL, CAIRO_LINE_JOIN_ROUND, CAIRO_LINE_JOIN_MITER};
    cairo_set_line_cap(cr_, st ? caps[st->props.startCap] : CAIRO_LINE_CAP_BUTT);
    cairo_set_line_join(cr_, st ? joins[st->props.lineJoin] : CAIRO_LINE_JOIN_MITER);
    if (st && !st->dashes.empty()) {
        std::vector<double> d;
        for (const float f : st->dashes) d.push_back(static_cast<double>(f * w));  // in stroke widths
        cairo_set_dash(cr_, d.data(), static_cast<int>(d.size()), static_cast<double>(st->props.dashOffset * w));
    } else {
        cairo_set_dash(cr_, nullptr, 0, 0);
    }
}
void ID2D1RenderTarget::FillRectangle(const D2D1_RECT_F& r, ID2D1Brush* b) {
    cairo_t* cr = Pen();
    Paint(b);
    cairo_rectangle(cr, r.left, r.top, r.right - r.left, r.bottom - r.top);
    cairo_fill(cr);
}
void ID2D1RenderTarget::DrawRectangle(const D2D1_RECT_F& r, ID2D1Brush* b, float w, ID2D1StrokeStyle* st) {
    cairo_t* cr = Pen();
    Paint(b);
    Line(w, st);
    cairo_rectangle(cr, r.left, r.top, r.right - r.left, r.bottom - r.top);
    cairo_stroke(cr);
}
void ID2D1RenderTarget::FillRoundedRectangle(const D2D1_ROUNDED_RECT& r, ID2D1Brush* b) {
    cairo_t* cr = Pen();
    Paint(b);
    RoundedPath(cr, r.rect, r.radiusX, r.radiusY);
    cairo_fill(cr);
}
void ID2D1RenderTarget::DrawRoundedRectangle(const D2D1_ROUNDED_RECT& r, ID2D1Brush* b, float w, ID2D1StrokeStyle* st) {
    cairo_t* cr = Pen();
    Paint(b);
    Line(w, st);
    RoundedPath(cr, r.rect, r.radiusX, r.radiusY);
    cairo_stroke(cr);
}
void ID2D1RenderTarget::FillEllipse(const D2D1_ELLIPSE& e, ID2D1Brush* b) {
    cairo_t* cr = Pen();
    Paint(b);
    EllipsePath(cr, e);
    cairo_fill(cr);
}
void ID2D1RenderTarget::DrawEllipse(const D2D1_ELLIPSE& e, ID2D1Brush* b, float w, ID2D1StrokeStyle* st) {
    cairo_t* cr = Pen();
    Paint(b);
    Line(w, st);
    EllipsePath(cr, e);
    cairo_stroke(cr);
}
void ID2D1RenderTarget::DrawLine(D2D1_POINT_2F a, D2D1_POINT_2F z, ID2D1Brush* b, float w, ID2D1StrokeStyle* st) {
    cairo_t* cr = Pen();
    Paint(b);
    Line(w, st);
    cairo_move_to(cr, a.x, a.y);
    cairo_line_to(cr, z.x, z.y);
    cairo_stroke(cr);
}
void ID2D1RenderTarget::FillGeometry(ID2D1Geometry* g, ID2D1Brush* b, ID2D1Brush*) {
    cairo_t* cr = Pen();
    Paint(b);
    g->Fill(cr);
}
void ID2D1RenderTarget::DrawGeometry(ID2D1Geometry* g, ID2D1Brush* b, float w, ID2D1StrokeStyle* st) {
    cairo_t* cr = Pen();
    Paint(b);
    Line(w, st);
    g->Path(cr);
    cairo_stroke(cr);
}
void ID2D1RenderTarget::DrawTextW(const wchar_t* s, UINT32 n, IDWriteTextFormat* f, const D2D1_RECT_F& r, ID2D1Brush* b, D2D1_DRAW_TEXT_OPTIONS o, DWRITE_MEASURING_MODE) {
    if (!f || n == 0) return;
    const auto shape = Shape(std::wstring(s, n), *f, std::max(0.0f, r.right - r.left), std::max(0.0f, r.bottom - r.top), false);
    cairo_t*   cr = Pen();
    const bool clip = (o & D2D1_DRAW_TEXT_OPTIONS_CLIP) != 0;
    if (clip) {
        cairo_save(cr);
        cairo_rectangle(cr, r.left, r.top, r.right - r.left, r.bottom - r.top);
        cairo_clip(cr);
    }
    Paint(b);
    cairo_move_to(cr, r.left + shape->x, r.top + shape->y);
    pango_cairo_show_layout(cr, shape->layout);
    if (clip) cairo_restore(cr);
}
void ID2D1RenderTarget::DrawTextLayout(D2D1_POINT_2F at, IDWriteTextLayout* l, ID2D1Brush* b, D2D1_DRAW_TEXT_OPTIONS o) {
    const TextShape& shape = l->Shape();
    cairo_t*         cr = Pen();
    const bool       clip = (o & D2D1_DRAW_TEXT_OPTIONS_CLIP) != 0;
    if (clip) {
        cairo_save(cr);
        cairo_rectangle(cr, at.x, at.y, l->max_w, l->max_h);
        cairo_clip(cr);
    }
    Paint(b);
    cairo_move_to(cr, at.x + shape.x, at.y + shape.y);
    pango_cairo_show_layout(cr, shape.layout);
    if (clip) cairo_restore(cr);
}

void ID2D1RenderTarget::PushAxisAlignedClip(const D2D1_RECT_F& r, D2D1_ANTIALIAS_MODE m) {
    cairo_t* cr = Pen();
    cairo_save(cr);
    cairo_set_antialias(cr, m == D2D1_ANTIALIAS_MODE_ALIASED ? CAIRO_ANTIALIAS_NONE : CAIRO_ANTIALIAS_DEFAULT);
    cairo_rectangle(cr, r.left, r.top, std::max(0.0f, r.right - r.left), std::max(0.0f, r.bottom - r.top));
    cairo_clip(cr);
}
void ID2D1RenderTarget::PopAxisAlignedClip() { if (cr_) cairo_restore(cr_); }
void ID2D1RenderTarget::PushLayer(const D2D1_LAYER_PARAMETERS& p, ID2D1Layer*) {
    cairo_t* cr = Pen();
    cairo_save(cr);
    if (p.contentBounds.left > -1e5f || p.contentBounds.right < 1e5f) {
        cairo_rectangle(cr, p.contentBounds.left, p.contentBounds.top, p.contentBounds.right - p.contentBounds.left, p.contentBounds.bottom - p.contentBounds.top);
        cairo_clip(cr);
    }
    if (p.geometricMask) {
        const cairo_matrix_t m = Matrix(p.maskTransform);
        cairo_transform(cr, &m);
        p.geometricMask->Clip(cr);
    }
    layers_.push_back(p.opacity);
    if (p.opacity < 1.0f) cairo_push_group(cr);
}
void ID2D1RenderTarget::PopLayer() {
    if (!cr_ || layers_.empty()) return;
    const float opacity = layers_.back();
    layers_.pop_back();
    if (opacity < 1.0f) {
        cairo_pop_group_to_source(cr_);
        cairo_paint_with_alpha(cr_, opacity);
    }
    cairo_restore(cr_);
}
void ID2D1DeviceContext::PushLayer(const D2D1_LAYER_PARAMETERS1& p, ID2D1Layer* l) {
    ID2D1RenderTarget::PushLayer(D2D1_LAYER_PARAMETERS{p.contentBounds, p.geometricMask, p.maskAntialiasMode, p.maskTransform, p.opacity, p.opacityBrush, D2D1_LAYER_OPTIONS_NONE}, l);
}

HRESULT ID2D1RenderTarget::CreateSolidColorBrush(const D2D1_COLOR_F& c, ID2D1SolidColorBrush** out) { *out = new ID2D1SolidColorBrush; (*out)->color = c; return S_OK; }
HRESULT ID2D1RenderTarget::CreateGradientStopCollection(const D2D1_GRADIENT_STOP* s, UINT32 n, ID2D1GradientStopCollection** out) {
    *out = new ID2D1GradientStopCollection;
    (*out)->stops.assign(s, s + n);
    return S_OK;
}
HRESULT ID2D1RenderTarget::CreateLinearGradientBrush(const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES& p, ID2D1GradientStopCollection* s, ID2D1LinearGradientBrush** out) {
    *out = new ID2D1LinearGradientBrush;
    (*out)->line = p;
    (*out)->stops = s->stops;
    return S_OK;
}
namespace {
HRESULT FillBitmap(ID2D1Bitmap* b, D2D1_SIZE_U size, const void* data, UINT32 pitch, D2D1_ALPHA_MODE alpha) {
    if (size.width == 0 || size.height == 0 || size.width > 32767 || size.height > 32767) return E_INVALIDARG;
    b->opaque  = alpha == D2D1_ALPHA_MODE_IGNORE;
    b->surface = cairo_image_surface_create(b->opaque ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32, static_cast<int>(size.width), static_cast<int>(size.height));
    if (cairo_surface_status(b->surface) != CAIRO_STATUS_SUCCESS) return E_OUTOFMEMORY;
    return data ? b->CopyFromMemory(nullptr, data, pitch) : S_OK;
}
}  // namespace
HRESULT ID2D1RenderTarget::CreateBitmap(D2D1_SIZE_U size, const void* data, UINT32 pitch, const D2D1_BITMAP_PROPERTIES& p, ID2D1Bitmap** out) {
    ComPtr<ID2D1Bitmap> b;
    b.Attach(new ID2D1Bitmap);
    const HRESULT hr = FillBitmap(b.Get(), size, data, pitch, p.pixelFormat.alphaMode);
    *out = SUCCEEDED(hr) ? b.Detach() : nullptr;
    return hr;
}
HRESULT ID2D1DeviceContext::CreateBitmap(D2D1_SIZE_U size, const void* data, UINT32 pitch, const D2D1_BITMAP_PROPERTIES1* p, ID2D1Bitmap1** out) {
    ComPtr<ID2D1Bitmap1> b;
    b.Attach(new ID2D1Bitmap1);
    const HRESULT hr = FillBitmap(b.Get(), size, data, pitch, p ? p->pixelFormat.alphaMode : D2D1_ALPHA_MODE_PREMULTIPLIED);
    *out = SUCCEEDED(hr) ? b.Detach() : nullptr;
    return hr;
}
HRESULT ID2D1DeviceContext::CreateBitmapFromDxgiSurface(IDXGISurface* s, const D2D1_BITMAP_PROPERTIES1*, ID2D1Bitmap1** out) {
    *out = new ID2D1Bitmap1;  // the same pixels
    (*out)->surface = cairo_surface_reference(s->surface);
    return S_OK;
}
HRESULT ID2D1DeviceContext::CreateBitmapBrush(ID2D1Bitmap* b, const D2D1_BITMAP_BRUSH_PROPERTIES1&, const D2D1_BRUSH_PROPERTIES& bp, ID2D1BitmapBrush1** out) {
    *out = new ID2D1BitmapBrush1;
    (*out)->bitmap = b;
    (*out)->opacity = bp.opacity;
    (*out)->transform = bp.transform;
    return S_OK;
}
HRESULT ID2D1DeviceContext::CreateCommandList(ID2D1CommandList** out) {
    *out = new ID2D1CommandList;
    (*out)->recording = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, nullptr);
    return S_OK;
}
void ID2D1DeviceContext::GetDevice(ID2D1Device** out) const { *out = new ID2D1Device; }
void ID2D1DeviceContext::GetTarget(ID2D1Image** out) const {
    *out = target_.Get();
    if (*out) (*out)->AddRef();
}
void ID2D1RenderTarget::DrawBits(cairo_surface_t* bits, const D2D1_RECT_F& to, float opacity, bool smooth, const D2D1_RECT_F* from) {
    const double w = cairo_image_surface_get_width(bits), h = cairo_image_surface_get_height(bits);
    const D2D1_RECT_F src = from ? *from : D2D1_RECT_F{0, 0, static_cast<float>(w), static_cast<float>(h)};
    const double sx = (to.right - to.left) / static_cast<double>(src.right - src.left), sy = (to.bottom - to.top) / static_cast<double>(src.bottom - src.top);
    if (!(sx > 0) || !(sy > 0)) return;
    cairo_t* cr = Pen();
    cairo_save(cr);
    cairo_rectangle(cr, to.left, to.top, to.right - to.left, to.bottom - to.top);
    cairo_clip(cr);
    cairo_translate(cr, to.left - src.left * sx, to.top - src.top * sy);
    cairo_scale(cr, sx, sy);
    cairo_set_source_surface(cr, bits, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), smooth ? CAIRO_FILTER_GOOD : CAIRO_FILTER_NEAREST);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_paint_with_alpha(cr, opacity);
    cairo_restore(cr);
}
void ID2D1DeviceContext::DrawBitmap(ID2D1Bitmap* b, const D2D1_RECT_F& to, float opacity, D2D1_INTERPOLATION_MODE m, const D2D1_RECT_F* from) {
    if (b) DrawBits(b->surface, to, opacity, m != D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, from);
}
void ID2D1DeviceContext::DrawImage(ID2D1Image* i, D2D1_POINT_2F at) {
    if (auto* b = dynamic_cast<ID2D1Bitmap*>(i)) {
        const D2D1_SIZE_F s = b->GetSize();
        return DrawBitmap(b, D2D1_RECT_F{at.x, at.y, at.x + s.width, at.y + s.height}, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
    }
    const auto* fx = dynamic_cast<ID2D1Effect*>(i);
    const auto* shape = fx ? dynamic_cast<ID2D1CommandList*>(fx->input.Get()) : nullptr;
    const auto* into = dynamic_cast<ID2D1Bitmap*>(target_.Get());
    if (!shape || !into) return;
    // The shadow, worked out at the target's size.
    const int        w = cairo_image_surface_get_width(into->surface), h = cairo_image_surface_get_height(into->surface);
    cairo_surface_t* mask = cairo_image_surface_create(CAIRO_FORMAT_A8, w, h);
    cairo_t*         mc = cairo_create(mask);
    cairo_set_source_surface(mc, shape->recording, at.x, at.y);
    cairo_paint(mc);
    cairo_destroy(mc);
    cairo_surface_flush(mask);
    uint8_t* const       p = cairo_image_surface_get_data(mask);
    const int            stride = cairo_image_surface_get_stride(mask);
    const int            radius = std::max(1, static_cast<int>(std::lround(fx->deviation * 0.94f)));  // three boxes near a Gaussian
    std::vector<uint8_t> line;
    for (int pass = 0; pass < 3; ++pass) {
        for (int y = 0; y < h; ++y) Box(p + static_cast<ptrdiff_t>(y) * stride, w, 1, radius, line);
        for (int x = 0; x < w; ++x) Box(p + x, h, stride, radius, line);
    }
    cairo_surface_mark_dirty(mask);
    cairo_t* cr = Pen();
    cairo_save(cr);
    cairo_identity_matrix(cr);
    cairo_set_source_rgba(cr, fx->color.x, fx->color.y, fx->color.z, fx->color.w);
    cairo_mask_surface(cr, mask, 0, 0);
    cairo_restore(cr);
    cairo_surface_destroy(mask);
}
