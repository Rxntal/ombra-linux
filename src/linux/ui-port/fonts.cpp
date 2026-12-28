// src/ombra-ui/ui/fonts.cpp for Linux: the same embedded fonts, handed to fontconfig, which Pango asks.
#include "ombra-ui/ui/fonts.h"

#include "ombra/log.h"

#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>

#include <mutex>
#include <sys/mman.h>
#include <unistd.h>

namespace ombra_ui {

UiFont UiFontFromKey(const std::string& key) {
    if (key == "system") return UiFont::System;
    if (key == "geist") return UiFont::Geist;
    return UiFont::Inter;
}

IDWriteFontCollection* EmbeddedFontCollection(IDWriteFactory* factory, UiFont font) {
    if (!factory || font == UiFont::System) return nullptr;
    static const bool added = [] {
        for (const int id : {OMBRA_RC_FONT_INTER_REGULAR, OMBRA_RC_FONT_INTER_SEMIBOLD, OMBRA_RC_FONT_GEIST_REGULAR, OMBRA_RC_FONT_GEIST_SEMIBOLD}) {
            HRSRC     res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
            // fontconfig reads files only. The descriptor stays open for the process, as the font does.
            const int fd = ::memfd_create("ombra-font", 0);
            const auto size = static_cast<ssize_t>(SizeofResource(nullptr, res));
            if (fd < 0 || ::write(fd, LockResource(res), static_cast<size_t>(size)) != size ||
                !FcConfigAppFontAddFile(FcConfigGetCurrent(), reinterpret_cast<const FcChar8*>(("/proc/self/fd/" + std::to_string(fd)).c_str())))
                ombra::Log::Warn("fonts: can't add the built-in font %d", id);
        }
        pango_fc_font_map_config_changed(PANGO_FC_FONT_MAP(pango_cairo_font_map_get_default()));
        return true;
    }();
    static IDWriteFontCollection1 collection;  // named by family; what the family is, fontconfig knows
    return added ? &collection : nullptr;
}

}  // namespace ombra_ui
