#!/bin/bash

set -eux

# Simplify the building of releases.
#
# Options:
#
# -a: Build an AppImage (x86_64) on Linux.
# -m: Build both x86_64 and ARM DMG on Mac.
# -n: Notarize the resulting binary (Mac only).
# -w: Build Windows releases (i686, x86_64, aarch64, armv7) with MinGW.
# -l: Build a legacy Windows release (i686, Qt 5) for Windows 7 and 8.1,
#     which Qt 6 doesn't support. This produces only a ZIP.

fatal() {
    echo "${@}" >&2
    exit 1
}

build_appimage=
build_legacy_windows=
build_mac=
build_windows=
notarize=

while getopts "almnw" o
do
    case "${o}" in
        a)
            build_appimage=1
            ;;
        l)
            build_legacy_windows=1
            ;;
        m)
            build_mac=1
            ;;
        n)
            notarize=1
            ;;
        w)
            build_windows=1
            ;;
        *)
            fatal "Usage: $0 [-almnw]"
            ;;
    esac
done

if [[ "${build_appimage}" ]]
then
    ./gargoyle-appimage.sh -c
fi

if [[ "${build_mac}" ]]
then
    if ! security show-keychain-info login.keychain > /dev/null 2>&1
    then
        echo "Keychain is locked; unlock before continuing"
        security unlock-keychain login.keychain
    fi

    rm -rf Gargoyle.app Gargoyle-x86_64.app
    PATH=/usr/local/bin:$PATH ./gargoyle_osx.sh -cn
    mv Gargoyle.app Gargoyle-x86_64.app
    PATH=/opt/homebrew/bin:$PATH ./gargoyle_osx.sh -cn

    binaries=(Gargoyle.app/Contents/Frameworks/*.dylib Gargoyle.app/Contents/PlugIns/* Gargoyle.app/Contents/MacOS/Gargoyle)

    for binary in "${binaries[@]}"
    do
        src="Gargoyle-x86_64.app/${binary#Gargoyle.app/}"
        lipo -create "${binary}" "${src}" -output "${binary}"
    done

    codesign -f -o runtime --sign "${APPLE_CERT_NAME}" "${binaries[@]}" Gargoyle.app
    ditto -c -k --keepParent Gargoyle.app Gargoyle.zip

    if [[ "${notarize}" ]]
    then
        xcrun notarytool submit Gargoyle.zip --apple-id "${APPLE_ID}" --team-id "${APPLE_TEAM_ID}" --wait
        xcrun stapler staple Gargoyle.app
    fi

    dmg_filename="Gargoyle-$(<VERSION).dmg"
    rm -f "${dmg_filename}"
    hdiutil create -fs "HFS+J" -ov -srcfolder Gargoyle.app/ "${dmg_filename}"
fi

if [[ "${build_windows}" ]]
then
    for arch in i686 x86_64 aarch64 armv7
    do
        ./windows.sh -c -a "${arch}"
        ./package-windows.sh "${arch}"
    done
fi

if [[ "${build_legacy_windows}" ]]
then
    ./windows.sh -c -5 -a i686
    ./package-windows.sh i686 win7
fi
