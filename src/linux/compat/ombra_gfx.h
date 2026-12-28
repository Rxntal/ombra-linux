// Direct2D, DirectWrite and the bits of D3D, DXGI, DirectComposition and WIC the shared window code
// (src/ombra-ui) uses, over Cairo, Pango, librsvg and gdk-pixbuf, so it builds on Linux unchanged and
// draws the same window. Everything is one process's, on the CPU: a target is a Cairo image surface.
// Only what that code calls; implemented in gfx.cpp.
#pragma once

#include "unknwn.h"
#include "wrl/client.h"

#include <cairo.h>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#define OMBRA_FLAGS(E)                                                                                                   \
    inline constexpr E operator|(E a, E b) { return static_cast<E>(static_cast<int>(a) | static_cast<int>(b)); }        \
    inline constexpr E operator&(E a, E b) { return static_cast<E>(static_cast<int>(a) & static_cast<int>(b)); }

// ---- plain values ----------------------------------------------------------------------------------

struct D2D1_POINT_2F { float x, y; };
struct D2D1_SIZE_F { float width, height; };
struct D2D1_SIZE_U { UINT32 width, height; };
struct D2D1_RECT_F { float left, top, right, bottom; };
struct D2D1_RECT_U { UINT32 left, top, right, bottom; };
struct D2D1_POINT_2U { UINT32 x, y; };
struct D2D1_COLOR_F { float r, g, b, a; };
struct D2D1_ROUNDED_RECT { D2D1_RECT_F rect; float radiusX, radiusY; };
struct D2D1_ELLIPSE { D2D1_POINT_2F point; float radiusX, radiusY; };
struct D2D1_VECTOR_4F { float x, y, z, w; };
struct D2D1_MATRIX_3X2_F {
    union {
        struct { float _11, _12, _21, _22, _31, _32; };
        struct { float m11, m12, m21, m22, dx, dy; };
    };
};
using D2D_POINT_2F = D2D1_POINT_2F;
using D2D_RECT_F = D2D1_RECT_F;
using D2D_SIZE_F = D2D1_SIZE_F;

enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_B8G8R8A8_UNORM = 87 };
enum D2D1_ALPHA_MODE { D2D1_ALPHA_MODE_UNKNOWN, D2D1_ALPHA_MODE_PREMULTIPLIED, D2D1_ALPHA_MODE_STRAIGHT, D2D1_ALPHA_MODE_IGNORE };
enum D2D1_ANTIALIAS_MODE { D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1_ANTIALIAS_MODE_ALIASED };
enum D2D1_CAP_STYLE { D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_SQUARE, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_TRIANGLE };
enum D2D1_LINE_JOIN { D2D1_LINE_JOIN_MITER, D2D1_LINE_JOIN_BEVEL, D2D1_LINE_JOIN_ROUND, D2D1_LINE_JOIN_MITER_OR_BEVEL };
enum D2D1_DASH_STYLE { D2D1_DASH_STYLE_SOLID, D2D1_DASH_STYLE_DASH, D2D1_DASH_STYLE_DOT, D2D1_DASH_STYLE_CUSTOM = 5 };
enum D2D1_FIGURE_BEGIN { D2D1_FIGURE_BEGIN_FILLED, D2D1_FIGURE_BEGIN_HOLLOW };
enum D2D1_FIGURE_END { D2D1_FIGURE_END_OPEN, D2D1_FIGURE_END_CLOSED };
enum D2D1_FILL_MODE { D2D1_FILL_MODE_ALTERNATE, D2D1_FILL_MODE_WINDING };
enum D2D1_SWEEP_DIRECTION { D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_SWEEP_DIRECTION_CLOCKWISE };
enum D2D1_ARC_SIZE { D2D1_ARC_SIZE_SMALL, D2D1_ARC_SIZE_LARGE };
enum D2D1_COMBINE_MODE { D2D1_COMBINE_MODE_UNION, D2D1_COMBINE_MODE_INTERSECT, D2D1_COMBINE_MODE_XOR, D2D1_COMBINE_MODE_EXCLUDE };
enum D2D1_EXTEND_MODE { D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_MIRROR };
enum D2D1_GAMMA { D2D1_GAMMA_2_2, D2D1_GAMMA_1_0 };
enum D2D1_INTERPOLATION_MODE { D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_INTERPOLATION_MODE_LINEAR, D2D1_INTERPOLATION_MODE_CUBIC,
                               D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR, D2D1_INTERPOLATION_MODE_ANISOTROPIC,
                               D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC };
enum D2D1_BITMAP_INTERPOLATION_MODE { D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR };
enum D2D1_BITMAP_OPTIONS { D2D1_BITMAP_OPTIONS_NONE = 0, D2D1_BITMAP_OPTIONS_TARGET = 1, D2D1_BITMAP_OPTIONS_CANNOT_DRAW = 2,
                           D2D1_BITMAP_OPTIONS_CPU_READ = 4 };
OMBRA_FLAGS(D2D1_BITMAP_OPTIONS)
enum D2D1_LAYER_OPTIONS { D2D1_LAYER_OPTIONS_NONE };
enum D2D1_LAYER_OPTIONS1 { D2D1_LAYER_OPTIONS1_NONE };
enum D2D1_DRAW_TEXT_OPTIONS { D2D1_DRAW_TEXT_OPTIONS_NONE = 0, D2D1_DRAW_TEXT_OPTIONS_NO_SNAP = 1, D2D1_DRAW_TEXT_OPTIONS_CLIP = 2,
                              D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT = 4 };
OMBRA_FLAGS(D2D1_DRAW_TEXT_OPTIONS)
enum D2D1_FACTORY_TYPE { D2D1_FACTORY_TYPE_SINGLE_THREADED, D2D1_FACTORY_TYPE_MULTI_THREADED };
enum D2D1_DEVICE_CONTEXT_OPTIONS { D2D1_DEVICE_CONTEXT_OPTIONS_NONE };
enum D2D1_DEBUG_LEVEL { D2D1_DEBUG_LEVEL_NONE, D2D1_DEBUG_LEVEL_INFORMATION = 3 };
enum D2D1_SVG_ATTRIBUTE_STRING_TYPE { D2D1_SVG_ATTRIBUTE_STRING_TYPE_SVG, D2D1_SVG_ATTRIBUTE_STRING_TYPE_ID };
enum D2D1_SHADOW_PROP { D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, D2D1_SHADOW_PROP_COLOR };

struct D2D1_FACTORY_OPTIONS { D2D1_DEBUG_LEVEL debugLevel; };
struct D2D1_PIXEL_FORMAT { DXGI_FORMAT format; D2D1_ALPHA_MODE alphaMode; };
struct D2D1_BITMAP_PROPERTIES { D2D1_PIXEL_FORMAT pixelFormat; float dpiX, dpiY; };
struct D2D1_BITMAP_PROPERTIES1 { D2D1_PIXEL_FORMAT pixelFormat; float dpiX, dpiY; D2D1_BITMAP_OPTIONS bitmapOptions; void* colorContext; };
struct D2D1_GRADIENT_STOP { float position; D2D1_COLOR_F color; };
struct D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES { D2D1_POINT_2F startPoint, endPoint; };
struct D2D1_BRUSH_PROPERTIES { float opacity; D2D1_MATRIX_3X2_F transform; };
struct D2D1_BITMAP_BRUSH_PROPERTIES1 { D2D1_EXTEND_MODE extendModeX, extendModeY; D2D1_INTERPOLATION_MODE interpolationMode; };
struct D2D1_ARC_SEGMENT { D2D1_POINT_2F point; D2D1_SIZE_F size; float rotationAngle; D2D1_SWEEP_DIRECTION sweepDirection; D2D1_ARC_SIZE arcSize; };
struct D2D1_BEZIER_SEGMENT { D2D1_POINT_2F point1, point2, point3; };
struct D2D1_STROKE_STYLE_PROPERTIES { D2D1_CAP_STYLE startCap, endCap, dashCap; D2D1_LINE_JOIN lineJoin; float miterLimit; D2D1_DASH_STYLE dashStyle; float dashOffset; };

inline constexpr D2D1_MATRIX_3X2_F kD2DIdentity{{{1, 0, 0, 1, 0, 0}}};

// ---- DirectWrite's values --------------------------------------------------------------------------

enum DWRITE_FACTORY_TYPE { DWRITE_FACTORY_TYPE_SHARED, DWRITE_FACTORY_TYPE_ISOLATED };
enum DWRITE_FONT_WEIGHT { DWRITE_FONT_WEIGHT_REGULAR = 400, DWRITE_FONT_WEIGHT_NORMAL = 400, DWRITE_FONT_WEIGHT_MEDIUM = 500,
                          DWRITE_FONT_WEIGHT_SEMI_BOLD = 600, DWRITE_FONT_WEIGHT_BOLD = 700 };
enum DWRITE_FONT_STYLE { DWRITE_FONT_STYLE_NORMAL };
enum DWRITE_FONT_STRETCH { DWRITE_FONT_STRETCH_NORMAL = 5 };
enum DWRITE_TEXT_ALIGNMENT { DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_TEXT_ALIGNMENT_CENTER };
enum DWRITE_PARAGRAPH_ALIGNMENT { DWRITE_PARAGRAPH_ALIGNMENT_NEAR, DWRITE_PARAGRAPH_ALIGNMENT_FAR, DWRITE_PARAGRAPH_ALIGNMENT_CENTER };
enum DWRITE_WORD_WRAPPING { DWRITE_WORD_WRAPPING_WRAP, DWRITE_WORD_WRAPPING_NO_WRAP, DWRITE_WORD_WRAPPING_EMERGENCY_BREAK };
enum DWRITE_TRIMMING_GRANULARITY { DWRITE_TRIMMING_GRANULARITY_NONE, DWRITE_TRIMMING_GRANULARITY_CHARACTER, DWRITE_TRIMMING_GRANULARITY_WORD };
enum DWRITE_MEASURING_MODE { DWRITE_MEASURING_MODE_NATURAL };
enum DWRITE_PIXEL_GEOMETRY { DWRITE_PIXEL_GEOMETRY_FLAT };
enum DWRITE_RENDERING_MODE1 { DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC = 5 };
enum DWRITE_GRID_FIT_MODE { DWRITE_GRID_FIT_MODE_DEFAULT, DWRITE_GRID_FIT_MODE_DISABLED };
enum DWRITE_LINE_SPACING_METHOD { DWRITE_LINE_SPACING_METHOD_DEFAULT, DWRITE_LINE_SPACING_METHOD_UNIFORM };
enum DWRITE_FONT_FEATURE_TAG { DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES = 1 };
struct DWRITE_FONT_FEATURE { DWRITE_FONT_FEATURE_TAG nameTag; UINT32 parameter; };
struct DWRITE_TRIMMING { DWRITE_TRIMMING_GRANULARITY granularity; UINT32 delimiter, delimiterCount; };
struct DWRITE_TEXT_RANGE { UINT32 startPosition, length; };
struct DWRITE_TEXT_METRICS { float left, top, width, widthIncludingTrailingWhitespace, height, layoutWidth, layoutHeight; UINT32 maxBidiReorderingDepth, lineCount; };
struct DWRITE_LINE_METRICS { UINT32 length, trailingWhitespaceLength, newlineLength; float height, baseline; BOOL isTrimmed; };
struct DWRITE_HIT_TEST_METRICS { UINT32 textPosition, length; float left, top, width, height; UINT32 bidiLevel; BOOL isText, isTrimmed; };
struct DWRITE_FONT_METRICS { uint16_t designUnitsPerEm, ascent, descent; int16_t lineGap; uint16_t capHeight, xHeight; };

// ---- objects ---------------------------------------------------------------------------------------

struct ID2D1Factory;
struct ID2D1Device;
struct ID2D1DeviceContext;
struct ID2D1GeometrySink;

struct ID2D1Resource : IUnknown {
    void GetFactory(ID2D1Factory** out) const;
};
struct ID2D1Image : ID2D1Resource {};
// The pixels: premultiplied BGRA, as Windows' and Cairo's.
struct ID2D1Bitmap : ID2D1Image {
    cairo_surface_t* surface = nullptr;
    bool             opaque = false;
    ~ID2D1Bitmap() override { if (surface) cairo_surface_destroy(surface); }
    D2D1_SIZE_F GetSize() const;
    D2D1_SIZE_U GetPixelSize() const;
    HRESULT CopyFromMemory(const D2D1_RECT_U* at, const void* data, UINT32 pitch);
};
struct ID2D1Bitmap1 : ID2D1Bitmap {};
struct ID2D1CommandList : ID2D1Image {
    cairo_surface_t* recording = nullptr;
    ~ID2D1CommandList() override { if (recording) cairo_surface_destroy(recording); }
    HRESULT Close() { return S_OK; }
};
// Only the shadow: the input's alpha, blurred, in one colour.
struct ID2D1Effect : ID2D1Image {
    Microsoft::WRL::ComPtr<ID2D1Image> input;
    float          deviation = 3.0f;
    D2D1_VECTOR_4F color{0, 0, 0, 1};
    void SetInput(UINT32, ID2D1Image* image) { input = image; }
    HRESULT SetValue(D2D1_SHADOW_PROP prop, float v) { if (prop == D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION) deviation = v; return S_OK; }
    HRESULT SetValue(D2D1_SHADOW_PROP prop, const D2D1_VECTOR_4F& v) { if (prop == D2D1_SHADOW_PROP_COLOR) color = v; return S_OK; }
};
inline const GUID CLSID_D2D1Shadow{};

struct ID2D1Brush : ID2D1Resource {
    float             opacity = 1.0f;
    D2D1_MATRIX_3X2_F transform = kD2DIdentity;
    void SetOpacity(float o) { opacity = o; }
    void SetTransform(const D2D1_MATRIX_3X2_F& m) { transform = m; }
    virtual void Use(cairo_t* cr, float extra) const = 0;  // as the source
};
struct ID2D1SolidColorBrush : ID2D1Brush {
    D2D1_COLOR_F color{};
    D2D1_COLOR_F GetColor() const { return color; }
    void SetColor(const D2D1_COLOR_F& c) { color = c; }
    void Use(cairo_t* cr, float extra) const override;
};
struct ID2D1GradientStopCollection : ID2D1Resource { std::vector<D2D1_GRADIENT_STOP> stops; };
struct ID2D1LinearGradientBrush : ID2D1Brush {
    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES line{};
    std::vector<D2D1_GRADIENT_STOP>       stops;
    void Use(cairo_t* cr, float extra) const override;
};
struct ID2D1BitmapBrush : ID2D1Brush {
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    void Use(cairo_t* cr, float extra) const override;
};
struct ID2D1BitmapBrush1 : ID2D1BitmapBrush {};

struct ID2D1StrokeStyle : ID2D1Resource {
    D2D1_STROKE_STYLE_PROPERTIES props{};
    std::vector<float>           dashes;
};
struct ID2D1Layer : ID2D1Resource {};

struct ID2D1Geometry : ID2D1Resource {
    virtual void Path(cairo_t* cr) const = 0;         // adds its outline to the current path
    virtual bool EvenOdd() const { return false; }
    virtual void Clip(cairo_t* cr) const;             // the clip becomes what it covers
    virtual void Fill(cairo_t* cr) const;             // with the source set
    HRESULT CombineWithGeometry(ID2D1Geometry* with, D2D1_COMBINE_MODE mode, const D2D1_MATRIX_3X2_F* m, ID2D1GeometrySink* sink) const;
    HRESULT GetBounds(const D2D1_MATRIX_3X2_F* m, D2D1_RECT_F* out) const;
    HRESULT FillContainsPoint(D2D1_POINT_2F pt, const D2D1_MATRIX_3X2_F* m, BOOL* in) const;
};
struct ID2D1RectangleGeometry : ID2D1Geometry { D2D1_RECT_F r{}; void Path(cairo_t* cr) const override; };
struct ID2D1RoundedRectangleGeometry : ID2D1Geometry { D2D1_ROUNDED_RECT r{}; void Path(cairo_t* cr) const override; };
struct ID2D1EllipseGeometry : ID2D1Geometry { D2D1_ELLIPSE e{}; void Path(cairo_t* cr) const override; };
struct ID2D1GeometryGroup : ID2D1Geometry {
    std::vector<Microsoft::WRL::ComPtr<ID2D1Geometry>> parts;
    bool even_odd = true;
    void Path(cairo_t* cr) const override { for (const auto& p : parts) p->Path(cr); }
    bool EvenOdd() const override { return even_odd; }
};
struct ID2D1PathGeometry : ID2D1Geometry {
    struct Step { enum Kind { Move, LineTo, Curve, Shut } kind; D2D1_POINT_2F a, b, c; };
    std::vector<Step> steps;
    bool              even_odd = true;
    // What CombineWithGeometry wrote here: drawn through clips instead of worked out as an outline.
    Microsoft::WRL::ComPtr<ID2D1Geometry> left, right;
    D2D1_COMBINE_MODE                     mode = D2D1_COMBINE_MODE_UNION;
    HRESULT Open(ID2D1GeometrySink** out);
    void Path(cairo_t* cr) const override;
    bool EvenOdd() const override { return even_odd; }
    void Clip(cairo_t* cr) const override;
    void Fill(cairo_t* cr) const override;
};
struct ID2D1GeometrySink : IUnknown {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    D2D1_POINT_2F at{}, start{};
    void SetFillMode(D2D1_FILL_MODE m) { path->even_odd = m == D2D1_FILL_MODE_ALTERNATE; }
    void BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN);
    void AddLine(D2D1_POINT_2F p);
    void AddLines(const D2D1_POINT_2F* p, UINT32 n) { for (UINT32 i = 0; i < n; ++i) AddLine(p[i]); }
    void AddBezier(const D2D1_BEZIER_SEGMENT& b);
    void AddArc(const D2D1_ARC_SEGMENT& a);
    void EndFigure(D2D1_FIGURE_END e);
    HRESULT Close() { return S_OK; }
};

struct D2D1_LAYER_PARAMETERS { D2D1_RECT_F contentBounds; ID2D1Geometry* geometricMask; D2D1_ANTIALIAS_MODE maskAntialiasMode;
                               D2D1_MATRIX_3X2_F maskTransform; float opacity; ID2D1Brush* opacityBrush; D2D1_LAYER_OPTIONS layerOptions; };
struct D2D1_LAYER_PARAMETERS1 { D2D1_RECT_F contentBounds; ID2D1Geometry* geometricMask; D2D1_ANTIALIAS_MODE maskAntialiasMode;
                                D2D1_MATRIX_3X2_F maskTransform; float opacity; ID2D1Brush* opacityBrush; D2D1_LAYER_OPTIONS1 layerOptions; };

// ---- text ------------------------------------------------------------------------------------------

struct IDWriteInlineObject : IUnknown {};
struct IDWriteTypography : IUnknown { bool tabular = false; HRESULT AddFontFeature(DWRITE_FONT_FEATURE f) { tabular |= f.nameTag == DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES; return S_OK; } };
struct IDWriteFont : IUnknown { std::wstring family; int weight = 400; void GetMetrics(DWRITE_FONT_METRICS* m) const; };
struct IDWriteFontFamily : IUnknown {
    std::wstring family;
    HRESULT GetFirstMatchingFont(DWRITE_FONT_WEIGHT w, DWRITE_FONT_STRETCH, DWRITE_FONT_STYLE, IDWriteFont** out);
};
struct IDWriteFontCollection : IUnknown {
    std::vector<std::wstring> families;  // empty: every one installed
    HRESULT FindFamilyName(const wchar_t* name, UINT32* index, BOOL* exists);
    HRESULT GetFontFamily(UINT32 index, IDWriteFontFamily** out);
};
struct IDWriteFontCollection1 : IDWriteFontCollection {};
struct IDWriteRenderingParams : IUnknown {
    bool grid_fit = true;
    float GetGamma() const { return 1.8f; }
    float GetEnhancedContrast() const { return 0.5f; }
    float GetClearTypeLevel() const { return 1.0f; }
    DWRITE_PIXEL_GEOMETRY GetPixelGeometry() const { return DWRITE_PIXEL_GEOMETRY_FLAT; }
};
struct IDWriteRenderingParams3 : IDWriteRenderingParams {};

struct IDWriteTextFormat : IUnknown {
    std::wstring family;
    Microsoft::WRL::ComPtr<IDWriteFontCollection> fonts;
    DWRITE_FONT_WEIGHT         weight = DWRITE_FONT_WEIGHT_REGULAR;
    float                      size = 13;
    DWRITE_TEXT_ALIGNMENT      align = DWRITE_TEXT_ALIGNMENT_LEADING;
    DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
    DWRITE_WORD_WRAPPING       wrap = DWRITE_WORD_WRAPPING_WRAP;
    DWRITE_TRIMMING            trimming{};
    HRESULT SetTextAlignment(DWRITE_TEXT_ALIGNMENT a) { align = a; Changed(); return S_OK; }
    HRESULT SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT a) { valign = a; Changed(); return S_OK; }
    HRESULT SetWordWrapping(DWRITE_WORD_WRAPPING w) { wrap = w; Changed(); return S_OK; }
    HRESULT SetTrimming(const DWRITE_TRIMMING* t, IDWriteInlineObject*) { trimming = *t; Changed(); return S_OK; }
    HRESULT GetTrimming(DWRITE_TRIMMING* t, IDWriteInlineObject** sign) const { *t = trimming; if (sign) *sign = nullptr; return S_OK; }
    float GetFontSize() const { return size; }
    DWRITE_FONT_WEIGHT GetFontWeight() const { return weight; }
    DWRITE_FONT_STRETCH GetFontStretch() const { return DWRITE_FONT_STRETCH_NORMAL; }
    DWRITE_FONT_STYLE GetFontStyle() const { return DWRITE_FONT_STYLE_NORMAL; }
    DWRITE_WORD_WRAPPING GetWordWrapping() const { return wrap; }
    DWRITE_TEXT_ALIGNMENT GetTextAlignment() const { return align; }
    DWRITE_PARAGRAPH_ALIGNMENT GetParagraphAlignment() const { return valign; }
    HRESULT GetFontCollection(IDWriteFontCollection** out) const;
    HRESULT GetFontFamilyName(wchar_t* out, UINT32 n) const;
    UINT32  GetFontFamilyNameLength() const { return static_cast<UINT32>(family.size()); }
    virtual void Changed() {}
};
struct TextShape;  // gfx.cpp: the Pango layout
struct IDWriteTextLayout : IDWriteTextFormat {
    std::wstring text;
    float        max_w = 0, max_h = 0;
    bool         tabular = false;
    mutable std::shared_ptr<TextShape> shape;
    const TextShape& Shape() const;
    void Changed() override { shape.reset(); }
    HRESULT SetMaxWidth(float w) { max_w = w; Changed(); return S_OK; }
    HRESULT SetMaxHeight(float h) { max_h = h; Changed(); return S_OK; }
    float GetMaxWidth() const { return max_w; }
    float GetMaxHeight() const { return max_h; }
    HRESULT SetTypography(IDWriteTypography* t, DWRITE_TEXT_RANGE) { tabular = t && t->tabular; Changed(); return S_OK; }
    HRESULT GetMetrics(DWRITE_TEXT_METRICS* m) const;
    HRESULT GetLineMetrics(DWRITE_LINE_METRICS* m, UINT32 max, UINT32* count) const;
    HRESULT HitTestPoint(float x, float y, BOOL* trailing, BOOL* inside, DWRITE_HIT_TEST_METRICS* m) const;
    HRESULT HitTestTextPosition(UINT32 pos, BOOL trailing, float* x, float* y, DWRITE_HIT_TEST_METRICS* m) const;
    HRESULT HitTestTextRange(UINT32 pos, UINT32 len, float ox, float oy, DWRITE_HIT_TEST_METRICS* m, UINT32 max, UINT32* count) const;
};
struct IDWriteFactory : IUnknown {
    HRESULT CreateTextFormat(const wchar_t* family, IDWriteFontCollection* fonts, DWRITE_FONT_WEIGHT w, DWRITE_FONT_STYLE, DWRITE_FONT_STRETCH,
                             float size, const wchar_t* locale, IDWriteTextFormat** out);
    HRESULT CreateTextLayout(const wchar_t* s, UINT32 n, IDWriteTextFormat* f, float w, float h, IDWriteTextLayout** out);
    HRESULT CreateEllipsisTrimmingSign(IDWriteTextFormat*, IDWriteInlineObject** out) { *out = new IDWriteInlineObject; return S_OK; }
    HRESULT CreateTypography(IDWriteTypography** out) { *out = new IDWriteTypography; return S_OK; }
    HRESULT CreateRenderingParams(IDWriteRenderingParams** out) { *out = new IDWriteRenderingParams; return S_OK; }
    HRESULT GetSystemFontCollection(IDWriteFontCollection** out, BOOL = FALSE) { *out = new IDWriteFontCollection; return S_OK; }
};
struct IDWriteFactory3 : IDWriteFactory {
    using IDWriteFactory::CreateRenderingParams;
    HRESULT CreateCustomRenderingParams(float, float, float, float, DWRITE_PIXEL_GEOMETRY, DWRITE_RENDERING_MODE1, DWRITE_GRID_FIT_MODE fit,
                                        IDWriteRenderingParams3** out) {
        *out = new IDWriteRenderingParams3;
        (*out)->grid_fit = fit != DWRITE_GRID_FIT_MODE_DISABLED;
        return S_OK;
    }
};
HRESULT DWriteCreateFactory(DWRITE_FACTORY_TYPE, REFIID iid, IUnknown** out);

// ---- the device context ----------------------------------------------------------------------------

struct IStream : IUnknown { std::string data; };
IStream* SHCreateMemStream(const BYTE* data, UINT size);

struct ID2D1SvgDocument;
struct ID2D1SvgElement : ID2D1Resource {
    ID2D1SvgDocument* doc = nullptr;
    bool              dot = false;  // the element with an id, else the root
    HRESULT SetAttributeValue(const wchar_t* name, D2D1_SVG_ATTRIBUTE_STRING_TYPE, const wchar_t* value);
    HRESULT SetAttributeValue(const wchar_t* name, float value);
};
struct ID2D1SvgDocument : ID2D1Resource {
    void*       handle = nullptr;  // RsvgHandle
    std::string stroke = "#FFFFFF", dot_fill, styled;
    float       opacity = 1.0f;
    bool        has_dot = false;
    ~ID2D1SvgDocument() override;
    void    GetRoot(ID2D1SvgElement** out);
    HRESULT FindElementById(const wchar_t* id, ID2D1SvgElement** out);
};

struct IDXGISurface;
struct IDXGIDevice;

struct ID2D1RenderTarget : ID2D1Resource {
    HRESULT CreateSolidColorBrush(const D2D1_COLOR_F& c, ID2D1SolidColorBrush** out);
    HRESULT CreateGradientStopCollection(const D2D1_GRADIENT_STOP* s, UINT32 n, ID2D1GradientStopCollection** out);
    HRESULT CreateGradientStopCollection(const D2D1_GRADIENT_STOP* s, UINT32 n, D2D1_GAMMA, D2D1_EXTEND_MODE, ID2D1GradientStopCollection** out) {
        return CreateGradientStopCollection(s, n, out);
    }
    HRESULT CreateLinearGradientBrush(const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES& p, ID2D1GradientStopCollection* s, ID2D1LinearGradientBrush** out);
    HRESULT CreateBitmap(D2D1_SIZE_U size, const void* data, UINT32 pitch, const D2D1_BITMAP_PROPERTIES& p, ID2D1Bitmap** out);
    HRESULT CreateLayer(ID2D1Layer** out) { *out = new ID2D1Layer; return S_OK; }

    void SetTransform(const D2D1_MATRIX_3X2_F& m) { transform_ = m; }
    void SetTransform(const D2D1_MATRIX_3X2_F* m) { transform_ = *m; }
    void GetTransform(D2D1_MATRIX_3X2_F* m) const { *m = transform_; }
    void SetAntialiasMode(D2D1_ANTIALIAS_MODE m) { aa_ = m; }
    D2D1_ANTIALIAS_MODE GetAntialiasMode() const { return aa_; }
    void SetTextRenderingParams(IDWriteRenderingParams* p) { text_params_ = p; }
    void GetTextRenderingParams(IDWriteRenderingParams** p) const;
    void SetDpi(float, float) {}
    void GetDpi(float* x, float* y) const { *x = *y = 96.0f; }
    D2D1_SIZE_F GetSize() const;

    void BeginDraw() {}
    HRESULT EndDraw(void* = nullptr, void* = nullptr);
    void Clear(const D2D1_COLOR_F& c);
    void Clear(const D2D1_COLOR_F* c = nullptr) { Clear(c ? *c : D2D1_COLOR_F{0, 0, 0, 0}); }

    void FillRectangle(const D2D1_RECT_F& r, ID2D1Brush* b);
    void FillRectangle(const D2D1_RECT_F* r, ID2D1Brush* b) { FillRectangle(*r, b); }
    void DrawRectangle(const D2D1_RECT_F& r, ID2D1Brush* b, float w = 1.0f, ID2D1StrokeStyle* st = nullptr);
    void FillRoundedRectangle(const D2D1_ROUNDED_RECT& r, ID2D1Brush* b);
    void FillRoundedRectangle(const D2D1_ROUNDED_RECT* r, ID2D1Brush* b) { FillRoundedRectangle(*r, b); }
    void DrawRoundedRectangle(const D2D1_ROUNDED_RECT& r, ID2D1Brush* b, float w = 1.0f, ID2D1StrokeStyle* st = nullptr);
    void DrawRoundedRectangle(const D2D1_ROUNDED_RECT* r, ID2D1Brush* b, float w = 1.0f, ID2D1StrokeStyle* st = nullptr) { DrawRoundedRectangle(*r, b, w, st); }
    void FillEllipse(const D2D1_ELLIPSE& e, ID2D1Brush* b);
    void DrawEllipse(const D2D1_ELLIPSE& e, ID2D1Brush* b, float w = 1.0f, ID2D1StrokeStyle* st = nullptr);
    void DrawLine(D2D1_POINT_2F a, D2D1_POINT_2F b, ID2D1Brush* brush, float w = 1.0f, ID2D1StrokeStyle* st = nullptr);
    void FillGeometry(ID2D1Geometry* g, ID2D1Brush* b, ID2D1Brush* = nullptr);
    void DrawGeometry(ID2D1Geometry* g, ID2D1Brush* b, float w = 1.0f, ID2D1StrokeStyle* st = nullptr);
    void DrawTextW(const wchar_t* s, UINT32 n, IDWriteTextFormat* f, const D2D1_RECT_F& r, ID2D1Brush* b,
                   D2D1_DRAW_TEXT_OPTIONS o = D2D1_DRAW_TEXT_OPTIONS_NONE, DWRITE_MEASURING_MODE = DWRITE_MEASURING_MODE_NATURAL);
    void DrawTextLayout(D2D1_POINT_2F at, IDWriteTextLayout* l, ID2D1Brush* b, D2D1_DRAW_TEXT_OPTIONS o = D2D1_DRAW_TEXT_OPTIONS_NONE);

    void PushAxisAlignedClip(const D2D1_RECT_F& r, D2D1_ANTIALIAS_MODE m);
    void PushAxisAlignedClip(const D2D1_RECT_F* r, D2D1_ANTIALIAS_MODE m) { PushAxisAlignedClip(*r, m); }
    void PopAxisAlignedClip();
    void PushLayer(const D2D1_LAYER_PARAMETERS& p, ID2D1Layer*);
    void PopLayer();

protected:
    ~ID2D1RenderTarget() override;
    void       Retarget(ID2D1Image* image);
    cairo_t*   Pen();  // the target's context under the current transform; never null
    void       Paint(ID2D1Brush* b) const { b->Use(cr_, 1.0f); }
    void       Line(float w, ID2D1StrokeStyle* st);
    void       DrawBits(cairo_surface_t* bits, const D2D1_RECT_F& to, float opacity, bool smooth, const D2D1_RECT_F* from);

    D2D1_MATRIX_3X2_F   transform_ = kD2DIdentity;
    D2D1_ANTIALIAS_MODE aa_ = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    Microsoft::WRL::ComPtr<IDWriteRenderingParams> text_params_;
    Microsoft::WRL::ComPtr<ID2D1Image>             target_;
    cairo_t*            cr_ = nullptr;
    std::vector<float>  layers_;  // each open layer's opacity; 1: only a clip
    // Targets left for another in the middle of a frame (a shadow being rendered), with the clips open on them.
    struct Left { Microsoft::WRL::ComPtr<ID2D1Image> target; cairo_t* cr; std::vector<float> layers; };
    std::vector<Left> left_;
};

struct ID2D1DeviceContext : ID2D1RenderTarget {
    using ID2D1RenderTarget::CreateBitmap;
    HRESULT CreateBitmap(D2D1_SIZE_U size, const void* data, UINT32 pitch, const D2D1_BITMAP_PROPERTIES1* p, ID2D1Bitmap1** out);
    HRESULT CreateBitmap(D2D1_SIZE_U size, const void* data, UINT32 pitch, const D2D1_BITMAP_PROPERTIES1& p, ID2D1Bitmap1** out) { return CreateBitmap(size, data, pitch, &p, out); }
    HRESULT CreateBitmapFromDxgiSurface(IDXGISurface* s, const D2D1_BITMAP_PROPERTIES1* p, ID2D1Bitmap1** out);
    HRESULT CreateBitmapBrush(ID2D1Bitmap* b, const D2D1_BITMAP_BRUSH_PROPERTIES1& p, const D2D1_BRUSH_PROPERTIES& bp, ID2D1BitmapBrush1** out);
    HRESULT CreateBitmapBrush(ID2D1Bitmap* b, const D2D1_BITMAP_BRUSH_PROPERTIES1& p, ID2D1BitmapBrush1** out) { return CreateBitmapBrush(b, p, {1, D2D1_MATRIX_3X2_F{1, 0, 0, 1, 0, 0}}, out); }
    HRESULT CreateCommandList(ID2D1CommandList** out);
    HRESULT CreateEffect(REFCLSID, ID2D1Effect** out) { *out = new ID2D1Effect; return S_OK; }
    void GetDevice(ID2D1Device** out) const;
    void SetTarget(ID2D1Image* image) { Retarget(image); }
    void GetTarget(ID2D1Image** out) const;
    void DrawBitmap(ID2D1Bitmap* b, const D2D1_RECT_F& to, float opacity, D2D1_INTERPOLATION_MODE m, const D2D1_RECT_F* from = nullptr);
    void DrawBitmap(ID2D1Bitmap* b, const D2D1_RECT_F* to, float opacity, D2D1_INTERPOLATION_MODE m, const D2D1_RECT_F* from = nullptr) { DrawBitmap(b, *to, opacity, m, from); }
    void DrawImage(ID2D1Image* i, D2D1_POINT_2F at = {0, 0});
    using ID2D1RenderTarget::PushLayer;
    void PushLayer(const D2D1_LAYER_PARAMETERS1& p, ID2D1Layer*);
};
struct ID2D1DeviceContext5 : ID2D1DeviceContext {
    HRESULT CreateSvgDocument(IStream* xml, D2D1_SIZE_F viewport, ID2D1SvgDocument** out);
    void    DrawSvgDocument(ID2D1SvgDocument* doc);
};
struct ID2D1Device : ID2D1Resource {
    HRESULT CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS, ID2D1DeviceContext** out) { *out = new ID2D1DeviceContext5; return S_OK; }
};
struct ID2D1Factory : IUnknown {
    HRESULT CreateRectangleGeometry(const D2D1_RECT_F& r, ID2D1RectangleGeometry** out);
    HRESULT CreateRoundedRectangleGeometry(const D2D1_ROUNDED_RECT& r, ID2D1RoundedRectangleGeometry** out);
    HRESULT CreateEllipseGeometry(const D2D1_ELLIPSE& e, ID2D1EllipseGeometry** out);
    HRESULT CreateGeometryGroup(D2D1_FILL_MODE m, ID2D1Geometry** parts, UINT32 n, ID2D1GeometryGroup** out);
    HRESULT CreatePathGeometry(ID2D1PathGeometry** out) { *out = new ID2D1PathGeometry; return S_OK; }
    HRESULT CreateStrokeStyle(const D2D1_STROKE_STYLE_PROPERTIES& p, const float* dashes, UINT32 n, ID2D1StrokeStyle** out);
};
struct ID2D1Factory1 : ID2D1Factory { HRESULT CreateDevice(IDXGIDevice*, ID2D1Device** out) { *out = new ID2D1Device; return S_OK; } };
HRESULT D2D1CreateFactory(D2D1_FACTORY_TYPE, REFIID iid, const D2D1_FACTORY_OPTIONS*, void** out);

// ---- the helpers -----------------------------------------------------------------------------------

namespace D2D1 {
inline D2D1_POINT_2F Point2F(float x = 0, float y = 0) { return {x, y}; }
inline D2D1_SIZE_F   SizeF(float w = 0, float h = 0) { return {w, h}; }
inline D2D1_SIZE_U   SizeU(UINT32 w = 0, UINT32 h = 0) { return {w, h}; }
inline D2D1_RECT_F   RectF(float l = 0, float t = 0, float r = 0, float b = 0) { return {l, t, r, b}; }
inline D2D1_RECT_U   RectU(UINT32 l = 0, UINT32 t = 0, UINT32 r = 0, UINT32 b = 0) { return {l, t, r, b}; }
inline D2D1_VECTOR_4F Vector4F(float x, float y, float z, float w) { return {x, y, z, w}; }
inline D2D1_RECT_F   InfiniteRect() { return {-1e6f, -1e6f, 1e6f, 1e6f}; }
inline D2D1_ROUNDED_RECT RoundedRect(const D2D1_RECT_F& r, float x, float y) { return {r, x, y}; }
inline D2D1_ELLIPSE  Ellipse(D2D1_POINT_2F p, float x, float y) { return {p, x, y}; }
inline D2D1_ARC_SEGMENT ArcSegment(D2D1_POINT_2F p, D2D1_SIZE_F s, float a, D2D1_SWEEP_DIRECTION d, D2D1_ARC_SIZE z) { return {p, s, a, d, z}; }
inline D2D1_BEZIER_SEGMENT BezierSegment(D2D1_POINT_2F a, D2D1_POINT_2F b, D2D1_POINT_2F c) { return {a, b, c}; }
inline D2D1_GRADIENT_STOP GradientStop(float p, const D2D1_COLOR_F& c) { return {p, c}; }
struct ColorF : D2D1_COLOR_F {
    enum Enum { Black = 0x000000, White = 0xffffff };
    ColorF(float r_, float g_, float b_, float a_ = 1.0f) : D2D1_COLOR_F{r_, g_, b_, a_} {}
    ColorF(UINT32 rgb, float a_ = 1.0f)
        : D2D1_COLOR_F{static_cast<float>((rgb >> 16) & 255) / 255.0f, static_cast<float>((rgb >> 8) & 255) / 255.0f, static_cast<float>(rgb & 255) / 255.0f, a_} {}
    ColorF(Enum rgb, float a_ = 1.0f) : ColorF(static_cast<UINT32>(rgb), a_) {}
};
struct Matrix3x2F : D2D1_MATRIX_3X2_F {
    Matrix3x2F() : D2D1_MATRIX_3X2_F(kD2DIdentity) {}
    Matrix3x2F(float a, float b, float c, float d, float e, float f) : D2D1_MATRIX_3X2_F{{{a, b, c, d, e, f}}} {}
    static Matrix3x2F Identity() { return {}; }
    static Matrix3x2F Translation(float x, float y) { return {1, 0, 0, 1, x, y}; }
    static Matrix3x2F Translation(D2D1_SIZE_F s) { return Translation(s.width, s.height); }
    static Matrix3x2F Scale(float x, float y, D2D1_POINT_2F c = {0, 0}) { return {x, 0, 0, y, c.x - x * c.x, c.y - y * c.y}; }
    static Matrix3x2F Scale(D2D1_SIZE_F s, D2D1_POINT_2F c = {0, 0}) { return Scale(s.width, s.height, c); }
    static Matrix3x2F Rotation(float deg, D2D1_POINT_2F c = {0, 0}) {
        const float a = deg * 3.14159265f / 180.0f, s = std::sin(a), k = std::cos(a);
        return {k, s, -s, k, c.x - c.x * k + c.y * s, c.y - c.x * s - c.y * k};
    }
    D2D1_POINT_2F TransformPoint(D2D1_POINT_2F p) const { return {p.x * _11 + p.y * _21 + _31, p.x * _12 + p.y * _22 + _32}; }
};
inline D2D1_MATRIX_3X2_F IdentityMatrix() { return kD2DIdentity; }
inline D2D1_PIXEL_FORMAT PixelFormat(DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE a = D2D1_ALPHA_MODE_UNKNOWN) { return {f, a}; }
inline D2D1_BITMAP_PROPERTIES BitmapProperties(D2D1_PIXEL_FORMAT f = {}, float x = 96, float y = 96) { return {f, x, y}; }
inline D2D1_BITMAP_PROPERTIES1 BitmapProperties1(D2D1_BITMAP_OPTIONS o = D2D1_BITMAP_OPTIONS_NONE, D2D1_PIXEL_FORMAT f = {}, float x = 96, float y = 96) { return {f, x, y, o, nullptr}; }
inline D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES LinearGradientBrushProperties(D2D1_POINT_2F a, D2D1_POINT_2F b) { return {a, b}; }
inline D2D1_BRUSH_PROPERTIES BrushProperties(float o = 1.0f, const D2D1_MATRIX_3X2_F& m = kD2DIdentity) { return {o, m}; }
inline D2D1_BITMAP_BRUSH_PROPERTIES1 BitmapBrushProperties1(D2D1_EXTEND_MODE x = D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE y = D2D1_EXTEND_MODE_CLAMP,
                                                            D2D1_INTERPOLATION_MODE m = D2D1_INTERPOLATION_MODE_LINEAR) { return {x, y, m}; }
inline D2D1_STROKE_STYLE_PROPERTIES StrokeStyleProperties(D2D1_CAP_STYLE a = D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE b = D2D1_CAP_STYLE_FLAT,
                                                          D2D1_CAP_STYLE c = D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN j = D2D1_LINE_JOIN_MITER, float miter = 10.0f,
                                                          D2D1_DASH_STYLE d = D2D1_DASH_STYLE_SOLID, float off = 0.0f) { return {a, b, c, j, miter, d, off}; }
inline D2D1_LAYER_PARAMETERS LayerParameters(const D2D1_RECT_F& r = InfiniteRect(), ID2D1Geometry* g = nullptr,
                                             D2D1_ANTIALIAS_MODE m = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, const D2D1_MATRIX_3X2_F& t = kD2DIdentity,
                                             float o = 1.0f, ID2D1Brush* b = nullptr, D2D1_LAYER_OPTIONS l = D2D1_LAYER_OPTIONS_NONE) { return {r, g, m, t, o, b, l}; }
inline D2D1_LAYER_PARAMETERS1 LayerParameters1(const D2D1_RECT_F& r = InfiniteRect(), ID2D1Geometry* g = nullptr,
                                               D2D1_ANTIALIAS_MODE m = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, const D2D1_MATRIX_3X2_F& t = kD2DIdentity,
                                               float o = 1.0f, ID2D1Brush* b = nullptr, D2D1_LAYER_OPTIONS1 l = D2D1_LAYER_OPTIONS1_NONE) { return {r, g, m, t, o, b, l}; }
}  // namespace D2D1
inline D2D1_MATRIX_3X2_F operator*(const D2D1_MATRIX_3X2_F& a, const D2D1_MATRIX_3X2_F& b) {
    return {{{a._11 * b._11 + a._12 * b._21, a._11 * b._12 + a._12 * b._22, a._21 * b._11 + a._22 * b._21, a._21 * b._12 + a._22 * b._22,
              a._31 * b._11 + a._32 * b._21 + b._31, a._31 * b._12 + a._32 * b._22 + b._32}}};
}

// ---- Direct3D, DXGI, DirectComposition: a texture is a Cairo surface, a swap chain one of them that Present
// hands to its window (winhost.cpp) ---------------------------------------------------------------------

enum D3D_FEATURE_LEVEL { D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1 };
enum D3D_DRIVER_TYPE { D3D_DRIVER_TYPE_UNKNOWN, D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
enum D3D11_USAGE { D3D11_USAGE_DEFAULT, D3D11_USAGE_STAGING = 3 };
enum D3D11_MAP { D3D11_MAP_READ = 1 };
enum : UINT { D3D11_CREATE_DEVICE_BGRA_SUPPORT = 0x20, D3D11_CREATE_DEVICE_VIDEO_SUPPORT = 0x800, D3D11_SDK_VERSION = 7, D3D11_BIND_SHADER_RESOURCE = 8,
              D3D11_BIND_RENDER_TARGET = 0x20, D3D11_CPU_ACCESS_READ = 0x20000, DXGI_USAGE_RENDER_TARGET_OUTPUT = 0x20 };
enum DXGI_SCALING { DXGI_SCALING_STRETCH };
enum DXGI_SWAP_EFFECT { DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL = 3 };
enum DXGI_ALPHA_MODE { DXGI_ALPHA_MODE_PREMULTIPLIED = 1 };
struct DXGI_SAMPLE_DESC { UINT Count, Quality; };
struct DXGI_ADAPTER_DESC { wchar_t Description[128]; };
struct DXGI_SWAP_CHAIN_DESC1 { UINT Width, Height; DXGI_FORMAT Format; BOOL Stereo; DXGI_SAMPLE_DESC SampleDesc; UINT BufferUsage, BufferCount;
                               DXGI_SCALING Scaling; DXGI_SWAP_EFFECT SwapEffect; DXGI_ALPHA_MODE AlphaMode; UINT Flags; };
struct D3D11_TEXTURE2D_DESC { UINT Width, Height, MipLevels, ArraySize; DXGI_FORMAT Format; DXGI_SAMPLE_DESC SampleDesc; D3D11_USAGE Usage; UINT BindFlags, CPUAccessFlags, MiscFlags; };
struct D3D11_MAPPED_SUBRESOURCE { void* pData; UINT RowPitch, DepthPitch; };

struct IDXGISurface : virtual IUnknown { cairo_surface_t* surface = nullptr; ~IDXGISurface() override { if (surface) cairo_surface_destroy(surface); } };
struct ID3D11Texture2D : IDXGISurface { D3D11_TEXTURE2D_DESC desc{}; void GetDesc(D3D11_TEXTURE2D_DESC* d) const { *d = desc; } };
struct IDXGIFactory2;
struct IDXGIAdapter : IUnknown {
    HRESULT GetParent(REFIID iid, void** out);
    HRESULT GetDesc(DXGI_ADAPTER_DESC* d) const { wcscpy_s(d->Description, L"Cairo"); return S_OK; }
};
struct IDXGIAdapter1 : IDXGIAdapter {};
struct IDXGIDevice : IUnknown { HRESULT GetAdapter(IDXGIAdapter** out) { *out = new IDXGIAdapter1; return S_OK; } };
struct ID3D11Device : IDXGIDevice {
    HRESULT CreateTexture2D(const D3D11_TEXTURE2D_DESC* d, const void*, ID3D11Texture2D** out);
    HRESULT GetDeviceRemovedReason() { return S_OK; }
};
struct ID3D11DeviceContext : IUnknown {
    void    CopyResource(ID3D11Texture2D* to, ID3D11Texture2D* from);
    HRESULT Map(ID3D11Texture2D* t, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE* out);
    void    Unmap(ID3D11Texture2D*, UINT) {}
};
HRESULT D3D11CreateDevice(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device** out, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** ctx);
struct IDXGISwapChain1 : IUnknown {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> buffer;
    HWND window = nullptr;
    HRESULT GetBuffer(UINT, REFIID iid, void** out) { return buffer->QueryInterface(iid, out); }
    HRESULT Present(UINT, UINT);  // winhost.cpp
    HRESULT ResizeBuffers(UINT, UINT w, UINT h, DXGI_FORMAT, UINT);
};
struct IDXGIFactory2 : IUnknown { HRESULT CreateSwapChainForComposition(ID3D11Device*, const DXGI_SWAP_CHAIN_DESC1* d, void*, IDXGISwapChain1** out); };

// DirectComposition: a tree of visuals per window, each a picture that may move, fade and be clipped over time.
// Commit draws the tree, and draws it again at every refresh while something in it moves (winhost.cpp).
struct IDCompositionAnimation : IUnknown {
    struct Cubic { double at; float c0, c1, c2, c3; };
    std::vector<Cubic> parts;
    double end = 0;
    float  last = 0;
    HRESULT AddCubic(double at, float c0, float c1, float c2, float c3) { parts.push_back({at, c0, c1, c2, c3}); return S_OK; }
    HRESULT End(double at, float v) { end = at; last = v; return S_OK; }
    float At(double t) const {
        if (t >= end || parts.empty()) return last;
        const Cubic* c = &parts.front();
        for (const Cubic& p : parts) if (p.at <= t) c = &p;
        const float x = static_cast<float>(std::max(0.0, t - c->at));
        return c->c0 + x * (c->c1 + x * (c->c2 + x * c->c3));
    }
};
struct CompositionValue {
    float value = 0;
    Microsoft::WRL::ComPtr<IDCompositionAnimation> moving;
    int64_t since = 0;
    void Set(float v) { value = v; moving.Reset(); }
    void Set(IDCompositionAnimation* a);
    float At(int64_t now, bool& more) const {
        if (!moving) return value;
        const double t = static_cast<double>(now - since) / 1e9;
        more |= t < moving->end;
        return moving->At(t);
    }
};
struct IDCompositionEffectGroup : IUnknown {
    CompositionValue opacity{1.0f, {}, 0};
    template <class T> HRESULT SetOpacity(T v) { opacity.Set(v); return S_OK; }
};
struct IDCompositionRectangleClip : IUnknown {
    CompositionValue left, top, right, bottom;
    float radius = 0;  // the same at every corner, as all of Ombra's are
#define OMBRA_EDGE(n, m) template <class T> HRESULT n(T v) { m.Set(v); return S_OK; }
    OMBRA_EDGE(SetLeft, left) OMBRA_EDGE(SetTop, top) OMBRA_EDGE(SetRight, right) OMBRA_EDGE(SetBottom, bottom)
#undef OMBRA_EDGE
#define OMBRA_SET(n) HRESULT n(float r) { radius = r; return S_OK; }
    OMBRA_SET(SetTopLeftRadiusX) OMBRA_SET(SetTopLeftRadiusY) OMBRA_SET(SetTopRightRadiusX) OMBRA_SET(SetTopRightRadiusY)
    OMBRA_SET(SetBottomLeftRadiusX) OMBRA_SET(SetBottomLeftRadiusY) OMBRA_SET(SetBottomRightRadiusX) OMBRA_SET(SetBottomRightRadiusY)
#undef OMBRA_SET
};
struct IDCompositionSurface : IUnknown {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> picture;
    HRESULT BeginDraw(const RECT*, REFIID iid, void** out, POINT* at) { *at = {0, 0}; return picture->QueryInterface(iid, out); }
    HRESULT EndDraw() { return S_OK; }
};
struct IDCompositionVisual : IUnknown {
    Microsoft::WRL::ComPtr<IDXGISwapChain1>            chain;
    Microsoft::WRL::ComPtr<IDCompositionSurface>       surface;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup>   effect;
    Microsoft::WRL::ComPtr<IDCompositionRectangleClip> clip;
    std::vector<Microsoft::WRL::ComPtr<IDCompositionVisual>> children;  // the last on top
    CompositionValue x, y;
    HRESULT SetEffect(IUnknown* e) { effect = dynamic_cast<IDCompositionEffectGroup*>(e); return S_OK; }
    template <class T> HRESULT SetOffsetX(T v) { x.Set(v); return S_OK; }
    template <class T> HRESULT SetOffsetY(T v) { y.Set(v); return S_OK; }
    HRESULT SetClip(IUnknown* c) { clip = dynamic_cast<IDCompositionRectangleClip*>(c); return S_OK; }
    HRESULT AddVisual(IDCompositionVisual* v, BOOL, IDCompositionVisual*) { children.emplace_back(v); return S_OK; }
    HRESULT RemoveVisual(IDCompositionVisual* v) { std::erase_if(children, [v](const auto& c) { return c.Get() == v; }); return S_OK; }
    HRESULT SetContent(IUnknown* c) { chain = dynamic_cast<IDXGISwapChain1*>(c); surface = dynamic_cast<IDCompositionSurface*>(c); return S_OK; }
    // Only a picture at its place: shown as it is presented, without drawing the tree.
    bool Plain() const { return children.empty() && !clip && !x.moving && !y.moving && x.value == 0 && y.value == 0 &&
                                (!effect || (!effect->opacity.moving && effect->opacity.value == 1)); }
};
struct IDCompositionTarget : IUnknown {
    HWND window = nullptr;
    Microsoft::WRL::ComPtr<IDCompositionVisual> root;
    IDCompositionTarget(HWND h);
    ~IDCompositionTarget() override;
    HRESULT SetRoot(IDCompositionVisual* v) { root = v; if (v && v->chain) v->chain->window = window; return S_OK; }
};
struct IDCompositionDevice : IUnknown {
    Microsoft::WRL::ComPtr<ID3D11Device> d3d;
    HRESULT CreateTargetForHwnd(HWND h, BOOL, IDCompositionTarget** out) { *out = new IDCompositionTarget(h); return S_OK; }
    HRESULT CreateVisual(IDCompositionVisual** out) { *out = new IDCompositionVisual; return S_OK; }
    HRESULT CreateAnimation(IDCompositionAnimation** out) { *out = new IDCompositionAnimation; return S_OK; }
    HRESULT CreateEffectGroup(IDCompositionEffectGroup** out) { *out = new IDCompositionEffectGroup; return S_OK; }
    HRESULT CreateRectangleClip(IDCompositionRectangleClip** out) { *out = new IDCompositionRectangleClip; return S_OK; }
    HRESULT CreateSurface(UINT w, UINT h, DXGI_FORMAT format, DXGI_ALPHA_MODE, IDCompositionSurface** out) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h; d.Format = format;
        auto* s = new IDCompositionSurface;
        ID3D11Device device;
        device.CreateTexture2D(&d, nullptr, &s->picture);
        *out = s;
        return S_OK;
    }
    HRESULT Commit();
};
// One refresh of the screen, at most 120 a second; WAIT_OBJECT_0 + i if a handle is set first (winhost.cpp).
DWORD DCompositionWaitForCompositorClock(UINT n, const HANDLE* handles, DWORD timeout_ms);
inline HRESULT DCompositionCreateDevice(IDXGIDevice*, REFIID iid, void** out) {
    Microsoft::WRL::ComPtr<IDCompositionDevice> d;
    d.Attach(new IDCompositionDevice);
    return d->QueryInterface(iid, out);
}

// ---- WIC: pictures, through gdk-pixbuf --------------------------------------------------------------

enum WICDecodeOptions { WICDecodeMetadataCacheOnDemand, WICDecodeMetadataCacheOnLoad };
enum WICBitmapDitherType { WICBitmapDitherTypeNone };
enum WICBitmapPaletteType { WICBitmapPaletteTypeCustom };
enum WICBitmapInterpolationMode { WICBitmapInterpolationModeFant = 3 };
enum WICBitmapEncoderCacheOption { WICBitmapEncoderNoCache = 2 };
using WICPixelFormatGUID = int;
constexpr int GUID_WICPixelFormat32bppBGRA = 1, GUID_WICPixelFormat32bppPBGRA = 2, GUID_ContainerFormatPng = 1;
struct WICRect { int X, Y, Width, Height; };
struct IWICBitmapSource : IUnknown {
    UINT w = 0, h = 0;
    std::vector<uint8_t> bgra;  // straight alpha, unless `premultiplied`
    bool premultiplied = false;
    HRESULT GetSize(UINT* a, UINT* b) const { *a = w; *b = h; return S_OK; }
    HRESULT CopyPixels(const WICRect* r, UINT stride, UINT size, BYTE* out) const;
};
struct IWICBitmap : IWICBitmapSource {};
struct IWICBitmapFrameDecode : IWICBitmapSource {};
struct IWICFormatConverter : IWICBitmapSource { HRESULT Initialize(IWICBitmapSource* s, int format, WICBitmapDitherType, void*, double, WICBitmapPaletteType); };
struct IWICBitmapScaler : IWICBitmapSource { HRESULT Initialize(IWICBitmapSource* s, UINT w, UINT h, WICBitmapInterpolationMode); };
struct IWICStream : IStream { std::wstring file; HRESULT InitializeFromFilename(const wchar_t* p, DWORD) { file = p; return S_OK; }
                              HRESULT InitializeFromMemory(const BYTE* p, DWORD n) { data.assign(reinterpret_cast<const char*>(p), n); return S_OK; } };
struct IWICBitmapDecoder : IUnknown { Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame; HRESULT GetFrame(UINT, IWICBitmapFrameDecode** out) { *out = frame.Get(); if (!frame) return E_FAIL; frame->AddRef(); return S_OK; } };
struct IWICBitmapFrameEncode : IWICBitmapSource {
    HRESULT Initialize(void*) { return S_OK; }
    HRESULT SetSize(UINT a, UINT b) { w = a; h = b; return S_OK; }
    HRESULT SetPixelFormat(WICPixelFormatGUID*) { return S_OK; }
    HRESULT WriteSource(IWICBitmapSource* s, const WICRect*) { w = s->w, h = s->h, bgra = s->bgra; return S_OK; }
    HRESULT WritePixels(UINT rows, UINT stride, UINT size, BYTE* from);
    HRESULT Commit() { return S_OK; }
};
struct IWICBitmapEncoder : IUnknown {
    std::wstring file; Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    HRESULT Initialize(IWICStream* s, WICBitmapEncoderCacheOption) { file = s->file; return S_OK; }
    HRESULT CreateNewFrame(IWICBitmapFrameEncode** out, void*) { frame.Attach(new IWICBitmapFrameEncode); *out = frame.Get(); (*out)->AddRef(); return S_OK; }
    HRESULT Commit();
};
struct IWICImagingFactory : IUnknown {
    HRESULT CreateStream(IWICStream** out) { *out = new IWICStream; return S_OK; }
    HRESULT CreateDecoderFromStream(IStream* s, void*, WICDecodeOptions, IWICBitmapDecoder** out);
    HRESULT CreateDecoderFromFilename(const wchar_t* path, void*, DWORD, WICDecodeOptions, IWICBitmapDecoder** out);
    HRESULT CreateFormatConverter(IWICFormatConverter** out) { *out = new IWICFormatConverter; return S_OK; }
    HRESULT CreateBitmapScaler(IWICBitmapScaler** out) { *out = new IWICBitmapScaler; return S_OK; }
    HRESULT CreateEncoder(int, void*, IWICBitmapEncoder** out) { *out = new IWICBitmapEncoder; return S_OK; }
    HRESULT CreateBitmapFromMemory(UINT w, UINT h, int, UINT stride, UINT size, const BYTE* from, IWICBitmap** out);
    HRESULT CreateBitmapFromHICON(HICON, IWICBitmap**) { return E_FAIL; }
};
inline const GUID CLSID_WICImagingFactory{[](IUnknown*) -> void* { return nullptr; }};
enum : DWORD { CLSCTX_INPROC_SERVER = 1, CLSCTX_ALL = 23 };
// The WIC factory is the only class there is.
HRESULT CoCreateInstance(REFCLSID, IUnknown*, DWORD, REFIID iid, void** out);
inline void CoTaskMemFree(void* p) { std::free(p); }

// A clip's thumbnail (thumbnail.cpp).
enum SIIGBF { SIIGBF_BIGGERSIZEOK = 1, SIIGBF_THUMBNAILONLY = 8 };

// The folder picker, the one common dialog there is.
constexpr DWORD FOS_PICKFOLDERS = 0x20, FOS_FORCEFILESYSTEM = 0x40, FOS_PATHMUSTEXIST = 0x800;
enum SIGDN { SIGDN_FILESYSPATH };
struct IShellItem : IUnknown {
    std::wstring path;
    HRESULT GetDisplayName(SIGDN, wchar_t** out) { *out = ::wcsdup(path.c_str()); return S_OK; }
};
struct IShellItemImageFactory : IShellItem { HRESULT GetImage(SIZE size, int flags, HBITMAP* out); };
struct IFileOpenDialog : IUnknown {
    std::wstring start, got;
    HRESULT GetOptions(DWORD* o) { *o = 0; return S_OK; }
    HRESULT SetOptions(DWORD) { return S_OK; }
    HRESULT SetFolder(IShellItem* i) { start = i->path; return S_OK; }
    HRESULT Show(HWND owner) { got = ShellPickFolder(owner, start); return got.empty() ? E_FAIL : S_OK; }
    HRESULT GetResult(IShellItem** out) { *out = new IShellItem; (*out)->path = got; return S_OK; }
};
inline HRESULT SHCreateItemFromParsingName(const wchar_t* path, void*, REFIID iid, void** out) {
    Microsoft::WRL::ComPtr<IShellItem> i;
    i.Attach(new IShellItemImageFactory);
    i->path = path;
    return i->QueryInterface(iid, out);
}
inline const GUID CLSID_FileOpenDialog{[](IUnknown*) -> void* { return nullptr; }};

// Moving a file to the trash, which clip_ops.cpp asks of the shell.
constexpr DWORD TSF_DELETE_RECYCLE_IF_POSSIBLE = 0x80, FOFX_RECYCLEONDELETE = 0x80000, FOF_NOCONFIRMATION = 0x10, FOF_SILENT = 4, FOF_NOERRORUI = 0x400;
struct IFileOperationProgressSink : IUnknown {
    virtual HRESULT StartOperations() = 0;
    virtual HRESULT FinishOperations(HRESULT) = 0;
    virtual HRESULT PreRenameItem(DWORD, IShellItem*, LPCWSTR) = 0;
    virtual HRESULT PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) = 0;
    virtual HRESULT PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) = 0;
    virtual HRESULT PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) = 0;
    virtual HRESULT PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) = 0;
    virtual HRESULT PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) = 0;
    virtual HRESULT PreDeleteItem(DWORD, IShellItem*) = 0;
    virtual HRESULT PostDeleteItem(DWORD, IShellItem*, HRESULT, IShellItem*) = 0;
    virtual HRESULT PreNewItem(DWORD, IShellItem*, LPCWSTR) = 0;
    virtual HRESULT PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) = 0;
    virtual HRESULT UpdateProgress(UINT, UINT) = 0;
    virtual HRESULT ResetTimer() = 0;
    virtual HRESULT PauseTimer() = 0;
    virtual HRESULT ResumeTimer() = 0;
};
struct IFileOperation : IUnknown {
    Microsoft::WRL::ComPtr<IShellItem> item;
    Microsoft::WRL::ComPtr<IFileOperationProgressSink> sink;
    HRESULT SetOwnerWindow(HWND) { return S_OK; }
    HRESULT SetOperationFlags(DWORD) { return S_OK; }
    HRESULT DeleteItem(IShellItem* i, IFileOperationProgressSink* s) { item = i; sink = s; return S_OK; }
    HRESULT PerformOperations();  // services.cpp
};
inline const GUID CLSID_FileOperation{[](IUnknown*) -> void* { return nullptr; }};
