// One frame of a clip as a texture, for the Clips page and the trim dialog.
#pragma once

#include <gdk/gdk.h>
#include <string>

namespace ombra::lin {

// The frame shown at `at_s`, scaled to `width`; null if the file can't be read. Slow: off the main thread.
// `exact` decodes from the keyframe before up to the moment itself; else the keyframe will do.
GdkTexture* ReadPicture(const std::string& path, double at_s, int width, bool exact);

}  // namespace ombra::lin
