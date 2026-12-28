#!/bin/sh
# Builds a wheel of puke's Python side (pyproject.toml) with the libraries
# it needs inside it (OpenImageIO, OpenColorIO, OpenCV...), so it installs
# with pip on Linux systems without them: as new as this one or newer (it
# uses this system's C library), for this Python version.
#
#   packaging/wheel.sh [WORK_DIR]          (default: build-wheel)
#
# PYTHON picks the Python (default python3); its version is the wheel's.
# Extra CMake options go in CMAKE_ARGS, e.g. on Ubuntu 22.04:
#   CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$HOME/.local/ocio-2.1 packaging/wheel.sh
# Built against the libraries from packaging/deps.sh, it's much smaller:
#   CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$PWD/build-deps/prefix packaging/wheel.sh
#
# auditwheel and patchelf (from PyPI, into WORK_DIR/tools) copy the
# libraries in.
set -eu

src=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "${1:-$src/build-wheel}" && cd "${1:-$src/build-wheel}" && pwd)
python=${PYTHON:-python3}

rm -rf "$work/raw" "$work/dist"
# shellcheck disable=SC2086
CMAKE_ARGS="${CMAKE_ARGS:-}" "$python" -m pip wheel --no-deps -w "$work/raw" "$src"

"$python" -m pip install --quiet --upgrade --target "$work/tools" "auditwheel>=6,<7" "patchelf>=0.14.5"
PYTHONPATH="$work/tools" PATH="$work/tools/bin:$PATH" "$python" -m auditwheel repair -w "$work/dist" "$work"/raw/*.whl
echo "built: $(ls "$work"/dist/*.whl)"
