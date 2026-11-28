#!/bin/bash

# Package a Windows build of Gargoyle into a ZIP (and optionally an NSIS
# installer). This is meant to be run after windows.sh or msvc.sh has
# populated build/dist with binaries and DLLs.
#
# Usage: package-windows.sh <architecture> [variant]
#
# Supported architectures: i686, x86_64, aarch64, armv7
#
# An NSIS installer is only created for i686 and x86_64, and only when no
# variant is given. A variant (e.g. "win7") is appended to the ZIP name.

set -ex

fatal() {
    echo "${@}" >&2
    exit 1
}

arch="${1:?Usage: $0 <architecture> [variant]}"
variant="${2:-}"

[[ -d build/dist ]] || fatal "build/dist does not exist; run a build script first"

case "${arch}" in
    i686|x86_64)
        if [[ -z "${variant}" ]]
        then
            export GARGOYLE_ARCH="${arch}"
            makensis -V4 installer.nsi
        fi
        ;;
    aarch64|armv7)
        ;;
    *)
        fatal "Unsupported arch: ${arch}"
        ;;
esac

cp licenses/*.txt build/dist
unix2dos -n garglk/garglk.ini build/dist/garglk.ini

# Import libraries are only useful for linking against Gargoyle's DLLs.
rm -f build/dist/*.dll.a

zip="gargoyle-$(<VERSION)-windows-${arch}${variant:+-${variant}}.zip"
rm -f "${zip}"
(cd build/dist && zip -r "../../${zip}" *)
