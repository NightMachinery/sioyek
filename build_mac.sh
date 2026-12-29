#!/usr/bin/env bash
set -exo pipefail

# prerequisite: brew install qt qt@5 freeglut mesa harfbuzz hiredis
export INCLUDE_PATH=/opt/homebrew/include
export LIBRARY_PATH=/opt/homebrew/lib

# Build MuPDF and the app for the same minimum macOS version. Without this,
# clang defaults MuPDF objects to the build machine's macOS version.
MACOSX_DEPLOYMENT_TARGET="$(command awk '/^[[:space:]]*QMAKE_MACOSX_DEPLOYMENT_TARGET[[:space:]]*=/ { print $3; exit }' pdf_viewer_build_config.pro)"
if [[ -z "${MACOSX_DEPLOYMENT_TARGET}" ]]; then
    echo "Missing macOS deployment target in pdf_viewer_build_config.pro" >&2
    exit 1
fi
export MACOSX_DEPLOYMENT_TARGET

incremental_p="${SIOYEK_BUILD_INCREMENTAL_P}"
# Using `SIOYEK_BUILD_INCREMENTAL_P=y` will cause the build script to become optimized for the local development builds and not publishing the app.

#sys_glut_clfags=`pkg-config --cflags glut gl`
#sys_glut_libs=`pkg-config --libs glut gl`
#sys_harfbuzz_clfags=`pkg-config --cflags harfbuzz`
#sys_harfbuzz_libs=`pkg-config --libs harfbuzz`

if [ -z ${MAKE_PARALLEL+x} ]; then export MAKE_PARALLEL=1; else echo "MAKE_PARALLEL defined"; fi
echo "MAKE_PARALLEL set to $MAKE_PARALLEL"

# Local fixes carried against the mupdf submodule (see docs/mupdf-patches.md).
./scripts/apply_mupdf_patches.sh

cd mupdf
#make USE_SYSTEM_HARFBUZZ=yes USE_SYSTEM_GLUT=yes SYS_GLUT_CFLAGS="${sys_glut_clfags}" SYS_GLUT_LIBS="${sys_glut_libs}" SYS_HARFBUZZ_CFLAGS="${sys_harfbuzz_clfags}" SYS_HARFBUZZ_LIBS="${sys_harfbuzz_libs}" -j 4
make HAVE_GLUT=no XLIBS="-L${LIBRARY_PATH}" -j$MAKE_PARALLEL
cd ..

qmake_opts=()
# Older Qt 6 headers use __yield without including its declaration when newer
# Apple Clang reports it as a builtin. Include the ARM intrinsic header first.
if [[ "$(uname -m)" == arm64 ]]; then
    qmake_opts+=("QMAKE_CXXFLAGS+=-include arm_acle.h")
fi
if test -n "${SIOYEK_NIGHT_P}" ; then
    qmake_opts+=("DEFINES+=NIGHT_P")
fi

if [[ "$1" != portable ]]; then
    qmake_opts+=("CONFIG+=non_portable")
fi

qmake "${qmake_opts[@]}" pdf_viewer_build_config.pro

make -j$MAKE_PARALLEL

rm -rf build 2> /dev/null
mkdir build
mv sioyek.app build/
cp -r pdf_viewer/shaders build/sioyek.app/Contents/Resources/shaders

cp pdf_viewer/prefs.config build/sioyek.app/Contents/Resources/prefs.config
cp pdf_viewer/prefs_user.config build/sioyek.app/Contents/Resources/prefs_user.config
cp pdf_viewer/keys.config build/sioyek.app/Contents/Resources/keys.config
cp pdf_viewer/keys_user.config build/sioyek.app/Contents/Resources/keys_user.config
cp tutorial.pdf build/sioyek.app/Contents/Resources/tutorial.pdf

if test -n "${SIOYEK_NIGHT_P}" ; then
    # register the sioyek:// URL scheme (handled in main.cpp, see docs/url-scheme.md)
    night_plist="build/sioyek.app/Contents/Info.plist"
    /usr/libexec/PlistBuddy -c "Delete :CFBundleURLTypes" "$night_plist" 2> /dev/null || true
    /usr/libexec/PlistBuddy \
        -c "Add :CFBundleURLTypes array" \
        -c "Add :CFBundleURLTypes:0 dict" \
        -c "Add :CFBundleURLTypes:0:CFBundleURLName string info.sioyek.sioyek.url" \
        -c "Add :CFBundleURLTypes:0:CFBundleURLSchemes array" \
        -c "Add :CFBundleURLTypes:0:CFBundleURLSchemes:0 string sioyek" \
        "$night_plist"
fi

if test -z "${incremental_p}" ; then
	# Capture the current PATH
	CURRENT_PATH=$(echo $PATH)

  # Define the path to the Info.plist file inside the app bundle
  INFO_PLIST="build/sioyek.app/Contents/Info.plist"

	# Add LSEnvironment key with PATH to Info.plist
	/usr/libexec/PlistBuddy -c "Add :LSEnvironment dict" "$INFO_PLIST" || echo "LSEnvironment already exists"
	/usr/libexec/PlistBuddy -c "Add :LSEnvironment:PATH string $CURRENT_PATH" "$INFO_PLIST" || /usr/libexec/PlistBuddy -c "Set :LSEnvironment:PATH $CURRENT_PATH" "$INFO_PLIST"

  # Hack is required to avoid race condition in macos in CI
  # See https://github.com/actions/runner-images/issues/7522
  if [[ -n "$GITHUB_ACTIONS" ]]; then
    echo killing...; sudo pkill -9 XProtect >/dev/null || true;
    echo waiting...; while pgrep XProtect; do sleep 3; done;
  fi
  macdeployqt build/sioyek.app -dmg
  codesign --force --deep --sign - build/sioyek.app
  zip -r sioyek-release-mac.zip build/sioyek.dmg
elif [[ -z "${GITHUB_ACTIONS:-}" ]]; then
  if [[ -n "${SIOYEK_INSTALL_P:-}" ]]; then
    bash "$(dirname "$0")/scripts/install_mac.sh"
  else
    build_uuid="$(otool -l build/sioyek.app/Contents/MacOS/sioyek | awk '/cmd LC_UUID/{found=1} found && /uuid / && !seen {print $2; seen=1}')"
    installed_uuid=""
    if [[ -x /Applications/sioyek.app/Contents/MacOS/sioyek ]]; then
      installed_uuid="$(otool -l /Applications/sioyek.app/Contents/MacOS/sioyek | awk '/cmd LC_UUID/{found=1} found && /uuid / && !seen {print $2; seen=1}')"
    fi
    if [[ "${build_uuid}" != "${installed_uuid}" ]]; then
      echo ""
      echo "NOTE: build/sioyek.app is NOT installed yet (/Applications/sioyek.app has a different build)."
      echo "Run ./scripts/install_mac.sh to install, sign, restart in the background, and verify."
    fi
  fi
fi
