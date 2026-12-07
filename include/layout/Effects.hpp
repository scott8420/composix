// Effects.hpp -- s375: a frame's drop shadow, feather and blur, drawn.
//
// One engine for every cairo target: the frame is drawn into a picture of
// itself (an ARGB image covering it and what its effects reach), softened
// there, and painted back -- its shadow first, offset, then the frame. On an
// image surface (the canvas, a PNG, the PDF/X-1a flattener) the picture is at
// the surface's own resolution; on a vector one (a PDF) at 300 ppi.
//
// Coordinates: the caller's user space. `unit` is user units per point (1 in
// a PDF / export, the zoom on the canvas), so the effects' sizes -- points --
// scale with it. `bounds` is where the frame draws (turned: its bounding box),
// in user units; `shape` adds the frame's outline as a path (for the feather).
#pragma once

#include "core/Doc.hpp"

#include <cairo.h>

#include <functional>

namespace composix::layout {

// How far past the frame's bounds its effects reach, points (shadow: its
// offset and softness; blur: its spread).
double effects_reach(const core::Effects& e);

// Draw a frame through its effects: `draw` paints it (into whatever cairo_t
// it's handed, in the same user space); none set -- `draw(cr)` alone.
void with_effects(cairo_t* cr, const core::Doc& d, const core::Effects& e, double unit, const core::Rect& bounds,
                  const std::function<void(cairo_t*)>& draw, const std::function<void(cairo_t*)>& shape);

// s375: the blur itself, exposed for the selftest -- three box passes (about
// a Gaussian of sigma `r` pixels) over a premultiplied ARGB32 image / an A8.
void blur_argb(cairo_surface_t* img, double r);
void blur_a8(cairo_surface_t* img, double r);

}  // namespace composix::layout
