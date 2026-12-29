#!/bin/sh
# Builds the libraries puke needs (OpenImageIO, OpenColorIO, OpenCV, and
# nlohmann_json, the one puke builds with but doesn't ship) from
# source, with only the parts puke uses, into one folder. The AppImage and
# the wheel bundle whatever libraries puke links to, and a distribution's
# OpenImageIO and OpenCV bring in video codecs, GDAL, MySQL and more.
#
#   packaging/deps.sh [PREFIX]             (default: build-deps/prefix)
#
# Then build puke against it, e.g.:
#   CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$PWD/build-deps/prefix packaging/wheel.sh
#
# Image formats kept: OpenEXR, TIFF, PNG, JPEG, camera raw (LibRaw), and
# OpenImageIO's built-in ones (DPX, Cineon, HDR, Targa, BMP...). OpenCV
# keeps the modules puke uses: core, imgproc and video. Only OpenImageIO,
# OpenColorIO and OpenCV are shared libraries; the rest are linked into
# them.
#
# Sources are downloaded once into build-deps/src, the versions below,
# checked against their SHA-256 sums. Needs a C++17 compiler, curl, zlib's
# headers and Python (PYTHON, default python3): with CMake older than 3.23,
# or no Ninja, it installs them from PyPI into build-deps/tools. Each library is built once: delete its
# build-deps/build/NAME.done to build it again.
set -eu

# url sha256
IMATH="https://github.com/AcademySoftwareFoundation/Imath/archive/refs/tags/v3.2.3.tar.gz e10c12b3f21f45bf08e09d4215d9c7691368d747beebd840de0b6fefed2df9f8"
OPENEXR="https://github.com/AcademySoftwareFoundation/openexr/archive/refs/tags/v3.5.5.tar.gz c31d62f76cec06f738d4521f4062b51977e3cf6fb2644a1d505de3d291d78e2d"
JPEG="https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/3.2.2.tar.gz 4472c52069c5e42ceb073ecf56cfb88c832227c7e04a6d2b53fe32cd47c7e4d9"
PNG="https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.59.tar.gz 2540302a1844ad2b2b501977abecfa850f265f97b78f065a712ab4074a89f5b5"
TIFF="https://gitlab.com/libtiff/libtiff/-/archive/v4.7.2/libtiff-v4.7.2.tar.gz 62b15f44c10106065211efa22a2dc77937bd97ee1f6e3afd2c9659010de112eb"
LIBRAW="https://github.com/LibRaw/LibRaw/archive/refs/tags/0.22.3.tar.gz 7edf96c5b70cff88980a02ab0fc8af125cb6a4a377985573c654439d9d02355c"
# LibRaw builds with autotools; this adds a CMake build for it.
LIBRAW_CMAKE="https://github.com/LibRaw/LibRaw-cmake/archive/eb98e4325aef2ce85d2eb031c2ff18640ca616d3.tar.gz 3cd218bf6d1254de86e27269541277fbfc5bae57a9002ce0b46fbe2a97088b43"
OCIO="https://github.com/AcademySoftwareFoundation/OpenColorIO/archive/refs/tags/v2.5.2.tar.gz 722601e01b78b7a12da4829cb450674935f404b0e508f3f20046fa77570e3272"
OIIO="https://github.com/AcademySoftwareFoundation/OpenImageIO/archive/refs/tags/v3.2.3.0.tar.gz c6d1211d3869852032eaaffe9a22f964ff2fe0feeee6b93b115dfb57c50a816e"
JSON="https://github.com/nlohmann/json/archive/refs/tags/v3.12.0.tar.gz 4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187"
OPENCV="https://github.com/opencv/opencv/archive/refs/tags/4.14.0.tar.gz ee8fb9b30eb60850431b4656447080e3737b56e45719c92b67f245950609f86e"

src=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "${1:-$src/build-deps/prefix}"
prefix=$(cd "${1:-$src/build-deps/prefix}" && pwd)
work="$src/build-deps"
mkdir -p "$work/src" "$work/build"

# OpenImageIO needs CMake 3.23.
python=${PYTHON:-python3}
tools=""
cmake_version=$(cmake --version 2>/dev/null | sed -n 's/^cmake version //p')
if [ "$(printf '%s\n' 3.23 "${cmake_version:-0}" | sort -V | head -1)" != 3.23 ]; then
    tools="$tools cmake>=3.23,<4"
fi
command -v ninja >/dev/null || tools="$tools ninja"
if [ -n "$tools" ]; then
    # shellcheck disable=SC2086
    "$python" -m pip install --quiet --upgrade --target "$work/tools" $tools
    export PATH="$work/tools/bin:$PATH" PYTHONPATH="$work/tools${PYTHONPATH:+:$PYTHONPATH}"
fi

# Downloads and unpacks a source archive; prints the folder it's in.
unpack() {  # name "url sha256"
    set -- "$1" $2
    archive="$work/src/$1.tar.gz"
    if [ ! -f "$archive" ] || ! echo "$3  $archive" | sha256sum -c --status; then
        curl -fsSL --retry 3 -o "$archive.part" "$2"
        echo "$3  $archive.part" | sha256sum -c --quiet || { echo "$1: checksum mismatch" >&2; exit 1; }
        mv "$archive.part" "$archive"
    fi
    rm -rf "${work:?}/src/$1"
    mkdir "$work/src/$1"
    tar xzf "$archive" -C "$work/src/$1" --strip-components=1
    echo "$work/src/$1"
}

build() {  # name "url sha256" [cmake options...]
    name=$1
    if [ -f "$work/build/$name.done" ]; then return; fi
    dir=$(unpack "$1" "$2")
    shift 2
    echo "== $name" >&2
    rm -rf "${work:?}/build/$name"
    cmake -S "$dir" -B "$work/build/$name" -G Ninja -Wno-dev \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_PREFIX_PATH="$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DBUILD_SHARED_LIBS=OFF \
        -DBUILD_TESTING=OFF \
        "$@" >"$work/build/$name.log" 2>&1 \
        || { tail -40 "$work/build/$name.log" >&2; exit 1; }
    cmake --build "$work/build/$name" >>"$work/build/$name.log" 2>&1 \
        && cmake --install "$work/build/$name" >>"$work/build/$name.log" 2>&1 \
        || { tail -40 "$work/build/$name.log" >&2; exit 1; }
    touch "$work/build/$name.done"
}

build json "$JSON" -DJSON_BuildTests=OFF -DJSON_Install=ON
build imath "$IMATH"
build openexr "$OPENEXR" \
    -DOPENEXR_BUILD_TOOLS=OFF -DOPENEXR_BUILD_EXAMPLES=OFF -DOPENEXR_INSTALL_DOCS=OFF \
    -DOPENEXR_FORCE_INTERNAL_DEFLATE=ON -DOPENEXR_FORCE_INTERNAL_OPENJPH=ON
build jpeg "$JPEG" \
    -DENABLE_SHARED=OFF -DWITH_TURBOJPEG=OFF -DWITH_TOOLS=OFF
build png "$PNG" \
    -DPNG_SHARED=OFF -DPNG_TESTS=OFF -DPNG_TOOLS=OFF
build tiff "$TIFF" \
    -Dtiff-tools=OFF -Dtiff-tests=OFF -Dtiff-contrib=OFF -Dtiff-docs=OFF \
    -Dlibdeflate=OFF -Dzstd=OFF -Dlzma=OFF -Dwebp=OFF -Djbig=OFF -Dlerc=OFF -Djpeg12=OFF -Dcxx=OFF
libraw=$(unpack libraw "$LIBRAW")
build libraw-cmake "$LIBRAW_CMAKE" \
    -DLIBRAW_PATH="$libraw" -DENABLE_OPENMP=OFF -DENABLE_LCMS=OFF -DENABLE_JASPER=OFF \
    -DENABLE_EXAMPLES=OFF -DENABLE_X3FTOOLS=OFF -DENABLE_RAWSPEED=OFF -DENABLE_DCRAW_DEBUG=OFF
build ocio "$OCIO" \
    -DBUILD_SHARED_LIBS=ON -DOCIO_INSTALL_EXT_PACKAGES=ALL \
    -DOCIO_BUILD_APPS=OFF -DOCIO_BUILD_TESTS=OFF -DOCIO_BUILD_GPU_TESTS=OFF \
    -DOCIO_BUILD_PYTHON=OFF -DOCIO_BUILD_DOCS=OFF -DOCIO_BUILD_OPENFX=OFF
# OpenImageIO: everything it would find on its own is switched off, apart
# from the libraries above (and fmt and robin-map, which it fetches).
build oiio "$OIIO" \
    -DBUILD_SHARED_LIBS=ON -DOpenImageIO_BUILD_MISSING_DEPS="fmt;Robinmap" \
    -DUSE_PYTHON=OFF -DUSE_QT=OFF -DUSE_JXL=OFF -DOIIO_BUILD_TOOLS=OFF -DOIIO_BUILD_TESTS=OFF \
    -DINSTALL_DOCS=OFF -DINSTALL_FONTS=OFF -DUSE_CCACHE=OFF \
    -DENABLE_libuhdr=OFF -DENABLE_libdeflate=OFF -DENABLE_zstd=OFF -DENABLE_WebP=OFF \
    -DENABLE_Freetype=OFF -DENABLE_OpenCV=OFF -DENABLE_TBB=OFF -DENABLE_DCMTK=OFF \
    -DENABLE_FFmpeg=OFF -DENABLE_GIF=OFF -DENABLE_Libheif=OFF -DENABLE_OpenJPEG=OFF \
    -DENABLE_openjph=OFF -DENABLE_OpenVDB=OFF -DENABLE_Ptex=OFF -DENABLE_BZip2=OFF \
    -DENABLE_hwy=OFF
build opencv "$OPENCV" \
    -DBUILD_SHARED_LIBS=ON -DBUILD_LIST=core,imgproc,video \
    -DBUILD_opencv_apps=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF \
    -DBUILD_JAVA=OFF -DBUILD_opencv_python3=OFF -DBUILD_DOCS=OFF \
    -DWITH_IPP=OFF -DWITH_TBB=OFF -DWITH_OPENMP=OFF -DWITH_OPENCL=OFF -DWITH_ITT=OFF \
    -DWITH_EIGEN=OFF -DWITH_LAPACK=OFF -DWITH_PROTOBUF=OFF -DWITH_ADE=OFF \
    -DWITH_VA=OFF -DWITH_VA_INTEL=OFF -DWITH_GTK=OFF -DWITH_QT=OFF -DWITH_FFMPEG=OFF \
    -DWITH_GSTREAMER=OFF -DWITH_V4L=OFF -DWITH_1394=OFF -DWITH_OPENEXR=OFF \
    -DWITH_JPEG=OFF -DWITH_PNG=OFF -DWITH_TIFF=OFF -DWITH_WEBP=OFF -DWITH_OPENJPEG=OFF \
    -DWITH_JASPER=OFF -DWITH_IMGCODEC_HDR=OFF -DWITH_IMGCODEC_SUNRASTER=OFF \
    -DWITH_IMGCODEC_PXM=OFF -DWITH_IMGCODEC_PFM=OFF -DOPENCV_GENERATE_PKGCONFIG=OFF

echo "built into $prefix"
