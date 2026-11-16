#pragma once
// plate/qpdf -- optional (s371, Composix): a page of a PDF FILE as a plate
// RawForm, read with qpdf. Its content (the page's streams joined), its
// /Resources and everything they reach -- fonts, images, patterns, shadings,
// ExtGStates -- copied whole, its streams' bytes untouched (their filters
// kept), so the page goes into plate's PDF exactly as it was: type as type,
// vectors as vectors. The page's /Rotate and its crop are folded in (qpdf's
// form for the page). Annotations aren't carried.
#include "plate/plate.hpp"

#include <optional>
#include <string>

namespace plate {

// `page` 0-based. nullopt (and `err`) when the file can't be read, is
// encrypted with a password, or has no such page.
std::optional<RawForm> pdf_page_form(const std::string& path, int page = 0, std::string* err = nullptr);
// How many pages the file has (0: not a PDF qpdf can read).
int pdf_page_count(const std::string& path);

}  // namespace plate
