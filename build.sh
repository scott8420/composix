#!/usr/bin/env bash
# Composix build. Deps (Ubuntu/Debian): libgtkmm-4.0-dev libspdlog-dev liblcms2-dev
#   libfontconfig-dev libfreetype-dev (s373: EPUB fonts; Fedora fontconfig-devel freetype-devel -- Pango brings them)
#   libharfbuzz-dev zlib1g-dev cmake g++ zip (s180: lcms2 was missing from this list).
# Optional (s187): libtiff-dev (Fedora: libtiff-devel) -- CMYK TIFFs print as CMYK.
# Optional (s194), for faster builds: ccache ninja-build mold (or lld).
# Optional (s213): clipper2-devel (Fedora) -- else the copy in third_party/clipper2 builds.
# Optional (s371): poppler-glib-devel qpdf-devel (Fedora; Ubuntu libpoppler-glib-dev libqpdf-dev)
#   -- placed PDFs: poppler draws them, qpdf carries them into the print PDF as themselves.
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"

# ── Dependencies ──────────────────────────────────────────────────────────────
# If something the build needs is missing, say what it is and print the line
# that installs it. This never installs anything itself.
#   ./build.sh --deps        only check; lists the optional extras too
#   SKIP_DEPS=1 ./build.sh   build without checking
# req/opt | test (any one passing will do) | what it is | Fedora | Debian/Ubuntu | Arch
DEPS=(
    "req|cmd:cmake|cmake (runs the build)|cmake|cmake|cmake"
    "req|cmd:c++|a C++ compiler|gcc-c++|g++|gcc"
    "req|cmd:make,cmd:ninja|make|make|make|make"
    "req|cmd:pkg-config|pkg-config (finds libraries)|pkgconf-pkg-config|pkg-config|pkgconf"
    "req|cmd:glib-compile-resources|GLib tools (pack the icons)|glib2-devel|libglib2.0-dev-bin|glib2-devel"
    "req|pc:gtkmm-4.0|gtkmm 4 (the windows and buttons)|gtkmm4.0-devel|libgtkmm-4.0-dev|gtkmm-4.0"
    "req|pc:spdlog,hdr:spdlog/spdlog.h|spdlog (logging)|spdlog-devel|libspdlog-dev|spdlog"
    "req|pc:lcms2 >= 2.9|Little CMS (color management)|lcms2-devel|liblcms2-dev|lcms2"
    "req|pc:harfbuzz-subset|HarfBuzz (fonts in PDFs)|harfbuzz-devel|libharfbuzz-dev|harfbuzz"
    "req|pc:zlib,hdr:zlib.h|zlib (compression)|zlib-ng-compat-devel|zlib1g-dev|zlib"
    "req|pc:fontconfig|fontconfig (finds fonts)|fontconfig-devel|libfontconfig-dev|fontconfig"
    "req|pc:freetype2|FreeType (fonts)|freetype-devel|libfreetype-dev|freetype2"
    "opt|pc:poppler-glib|Poppler (shows PDFs)|poppler-glib-devel|libpoppler-glib-dev|poppler-glib"
    "opt|pc:libqpdf,hdr:qpdf/QPDF.hh|qpdf (writes PDFs)|qpdf-devel|libqpdf-dev|qpdf"
    "opt|pc:libtiff-4,hdr:tiffio.h|libtiff (TIFF images)|libtiff-devel|libtiff-dev|libtiff"
    "opt|pc:hunspell|Hunspell (spelling)|hunspell-devel|libhunspell-dev|hunspell"
)

dep_found() {   # dep_found "kind:name,kind:name" -- true if any one is here
    local t m IFS=,
    for t in $1; do
        case $t in
            cmd:*)  if command -v "${t#cmd:}" >/dev/null 2>&1; then return 0; fi ;;
            pc:*)   if pkg-config --exists "${t#pc:}" >/dev/null 2>&1; then return 0; fi ;;
            hdr:*)  if echo "#include <${t#hdr:}>" | "${CXX:-c++}" -E -x c++ - >/dev/null 2>&1; then return 0; fi ;;
            perl:*) m="${t#perl:}"
                    if perl -e "use ${m// /; use };" >/dev/null 2>&1; then return 0; fi ;;
        esac
    done
    return 1
}

check_deps() {   # check_deps req|opt -- lists what's missing; true if nothing is
    local want=$1 col=0 tool="" ids="" row need test what fed deb arch pkg
    local lacking=() pkgs=()
    if [ -r /etc/os-release ]; then ids=" $(. /etc/os-release; echo "${ID:-} ${ID_LIKE:-}") "; fi
    case $ids in
        *" fedora "*|*" rhel "*)   tool="sudo dnf install"; col=1 ;;
        *" debian "*|*" ubuntu "*) tool="sudo apt install"; col=2 ;;
        *" arch "*)                tool="sudo pacman -S --needed"; col=3 ;;
    esac
    for row in "${DEPS[@]}"; do
        IFS='|' read -r need test what fed deb arch <<< "$row"
        if [ "$need" != "$want" ] || dep_found "$test"; then continue; fi
        case $col in 1) pkg=$fed ;; 2) pkg=$deb ;; 3) pkg=$arch ;; *) pkg="-" ;; esac
        if [ $col != 0 ] && [ "$pkg" = "-" ]; then what="$what -- not packaged for this system"; fi
        lacking+=("$what")
        if [ "$pkg" != "-" ] && [[ " ${pkgs[*]-} " != *" $pkg "* ]]; then pkgs+=("$pkg"); fi
    done
    if [ ${#lacking[@]} -eq 0 ]; then return 0; fi
    echo ""
    if [ "$want" = req ]; then echo "Composix needs these before it can build:"
    else echo "Optional -- Composix builds without these, but does more with them:"; fi
    echo ""
    printf '    %s\n' "${lacking[@]}"
    echo ""
    if [ ${#pkgs[@]} -gt 0 ]; then
        echo "To install:"
        echo ""
        echo "    $tool ${pkgs[*]}"
        echo ""
    elif [ $col = 0 ]; then
        echo "Install the development packages for these with your system's package manager."
        echo ""
    fi
    return 1
}

if [ "${1:-}" = "--deps" ]; then
    ok=0
    if check_deps req; then echo "Composix: everything needed to build is installed."; else ok=1; fi
    check_deps opt || true
    exit $ok
elif [ "${SKIP_DEPS:-0}" != 1 ] && ! check_deps req; then
    echo "Then run this again. (Nothing was installed or built."
    echo "To build without this check: SKIP_DEPS=1 ./build.sh)"
    exit 1
fi
# ──────────────────────────────────────────────────────────────────────────────

# s194: Ninja when it's installed (a fresh build dir only -- an old Makefile
# build keeps its generator). ccache / mold / lld: CMakeLists.txt finds them.
gen=()
if [ ! -f build/CMakeCache.txt ] && command -v ninja >/dev/null 2>&1; then gen=(-G Ninja); fi
cmake -B build "${gen[@]}"
cmake --build build --parallel "$(nproc)"
echo ""
echo "Built: ./build/composix  and  ./build/composix_selftest"
echo "Smoke: ./build/composix_selftest"
