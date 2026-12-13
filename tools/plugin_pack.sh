#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# The desktop plugin's packages (docs/PLUGIN.md "Packages"; as Frodhes' tools/plugin_pack.sh): ready to hand out.
# The bundles first: make plugin (macOS), tools/plugin_win.sh build, tools/plugin_linux.sh build (their pack step
# calls this script; make plugin-pack calls it for macOS).
#   tools/plugin_pack.sh macos   [BUILD] [OUT]    OUT/textura-plugin-macos-universal.pkg and .zip
#   tools/plugin_pack.sh windows [BUILD] [OUT]    OUT/textura-plugin-windows-x64.zip
#   tools/plugin_pack.sh linux   [BUILD] [OUT]    OUT/textura-plugin-linux-<x86_64|aarch64>.zip (the bundle's arch)
# BUILD defaults to build/plugin, build/plugin/win-x86_64, build/plugin/linux-x86_64; OUT to build/plugin/pkg.
# Every package carries the GPL (LICENSE.txt), the font's licence (OFL-InterTight.txt), the source offer
# (SOURCE.txt), THIRD-PARTY-NOTICES.txt (the licence texts of what the binaries contain, from the pinned checkouts)
# and INSTALL.txt (where the files go); the VST3 bundle (on macOS every bundle) carries the licences in
# Contents/Resources too. The user manual (Textura-Plugin-Manual.pdf) goes in when it has been made first (make
# plugin-manual; TXP_MANUAL=FILE).
#
# macOS signing (docs/PLUGIN.md "Signing (macOS)"). With a Developer ID in the keychain and a notarytool profile the
# bundles are signed (hardened runtime, secure timestamp), the .pkg is signed, both are notarized and stapled.
# Without them every bundle is signed ad hoc and the .pkg is unsigned, and the script says so.
#   TX_SIGN=0|1                 0: never sign; 1: sign or fail; unset: sign when everything below is there
#   TX_SIGN_ID="Developer ID Application: NAME (TEAMID)"   the bundles (default: the first such identity found)
#   TX_INSTALLER_ID="Developer ID Installer: NAME (TEAMID)" the .pkg (default: the first such identity found)
#   TX_NOTARY_PROFILE=NAME      xcrun notarytool store-credentials' keychain profile (default textura-notary)
#   TX_NOTARY_KEYCHAIN=FILE     the keychain that holds the profile (default: the search list; CI's temporary one)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEPS=${TXP_DEPS_DIR:-"$ROOT/.local/plugin-deps"}
OFL="$ROOT/assets/fonts/OFL-InterTight.txt"
MANUAL=${TXP_MANUAL:-"$ROOT/build/plugin/pkg/Textura-Plugin-Manual.pdf"}   # (tools/plugin_manual_pdf.sh)
ID=io.github.leonardomirabal.textura   # the .pkg's identifiers (the bundles' own: plugin/CMakeLists.txt)

die() { echo "plugin_pack: $*" >&2; exit 1; }
notary() {   # xcrun notarytool ARGS, in TX_NOTARY_KEYCHAIN when it is set
    if [ -n "${TX_NOTARY_KEYCHAIN:-}" ]; then xcrun notarytool "$@" --keychain "$TX_NOTARY_KEYCHAIN"
    else xcrun notarytool "$@"; fi
}
again() {   # TRIES WAIT COMMAND...: a step that talks to Apple (the timestamp server, the notary service, the ticket
    # CDN) tried again on a failure, WAIT, 2 WAIT, 3 WAIT ... s apart; what it made is checked after, as always
    _at=$1; _aw=$2; shift 2; _ak=1   # (own names: sh has no locals, and macos() has a $t)
    until "$@"; do
        [ "$_ak" -lt "$_at" ] || { echo "plugin_pack: failed $_ak times: $*" >&2; return 1; }
        echo "plugin_pack: try $_ak failed: $* (again in $((_aw * _ak)) s)" >&2; sleep $((_aw * _ak)); _ak=$((_ak + 1))
    done
}

notices() {   # DIR macos|windows|linux: LICENSE.txt, OFL-InterTight.txt, SOURCE.txt, THIRD-PARTY-NOTICES.txt
    mkdir -p "$1"
    cp "$ROOT/LICENSE" "$1/LICENSE.txt"
    cp "$OFL" "$1/OFL-InterTight.txt"
    if [ -f "$MANUAL" ]; then cp "$MANUAL" "$1/"; fi   # (the user manual, when make plugin-manual has made it)
    cat > "$1/SOURCE.txt" <<EOF
Textura is free software under the GNU General Public License, version 3 only (LICENSE.txt). It is based on Frodhes.
Its complete source, the plugin's build files and the exact versions of every dependency (plugin/deps.lock) are at
https://github.com/leonardoMirabal/textura. The plugin is built from plugin/ (docs/PLUGIN.md).
EOF
    n=$1/THIRD-PARTY-NOTICES.txt
    {
        echo "Third-party material in the Textura plugin binaries"
        echo "==================================================="
        echo
        echo "Textura itself: GPL-3.0-only (LICENSE.txt). The binaries also contain the following, each under its"
        echo "own licence, reproduced below from the exact versions built (plugin/deps.lock)."
        echo
        echo "  CLAP (the plugin API headers)                 MIT         https://github.com/free-audio/clap"
        if [ "$2" = macos ]; then
        echo "  clap-wrapper (the VST3 and Audio Unit layers)  MIT         https://github.com/free-audio/clap-wrapper"
        else
        echo "  clap-wrapper (the VST3 layer)                  MIT         https://github.com/free-audio/clap-wrapper"
        fi
        echo "    with its copy of {fmt}                       MIT         https://github.com/fmtlib/fmt"
        echo "    and the PreSonus gain-reduction header       public domain"
        echo "  VST3 SDK                                       MIT         https://github.com/steinbergmedia/vst3sdk"
        [ "$2" = macos ] &&
        echo "  AudioUnitSDK (the Audio Unit only)             Apache-2.0  https://github.com/apple/AudioUnitSDK"
        [ "$2" = windows ] &&
        echo "  The Microsoft C/C++ runtime, linked statically  Microsoft's redistribution terms (no notice needed)"
        [ "$2" = linux ] &&
        echo "  libstdc++ and libgcc (GCC runtime)             GPL-3.0 WITH GCC-exception-3.1"
        echo "  Inter Tight (the window's font)                SIL OFL 1.1 (OFL-InterTight.txt, and below)"
        echo
        if [ "$2" = macos ]; then
        echo "VST is a trademark of Steinberg Media Technologies GmbH. Audio Units is a trademark of Apple Inc."
        echo "Textura is not made or endorsed by either company."
        else
        echo "VST is a trademark of Steinberg Media Technologies GmbH. Textura is not made or endorsed by it."
        fi
        sect() { echo; echo "------------------------------------------------------------------------------"; echo "$1";
                 echo "------------------------------------------------------------------------------"; echo; cat "$2"; }
        sect "CLAP" "$DEPS/clap/LICENSE"
        sect "clap-wrapper" "$DEPS/clap-wrapper/LICENSE"
        sect "{fmt} (clap-wrapper/libs/fmt; its licence, from format.h)" /dev/stdin <<'FMT'
Copyright (c) 2012 - present, Victor Zverovich and {fmt} contributors

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

--- Optional exception to the license ---

As an exception, if, as a result of your compiling your source code, portions
of this Software are embedded into a machine-executable object form of such
source code, you may redistribute such embedded portions in such object form
without including the above copyright and permission notices.
FMT
        sect "VST3 SDK" "$DEPS/vst3sdk/LICENSE.txt"
        sect "Inter Tight (the window's font)" "$OFL"
        if [ "$2" = macos ]; then sect "AudioUnitSDK" "$DEPS/audiounitsdk/LICENSE.txt"; fi
    } > "$n"
    grep -q "MIT License" "$n" || die "notices: a licence text is missing"
}

zipdir() {   # PARENT NAME ZIP: a zip of PARENT/NAME, with fixed times (the same bundles give the same zip)
    find "$1/$2" -exec touch -t 202601010000 {} +
    rm -f "$3"
    (cd "$1" && cmake -E tar cf "$3" --format=zip "$2")
}

sign_setup() {   # SIGN_ID, INSTALLER_ID, PROFILE: set to sign and notarize, or SIGN_ID empty (ad hoc), said either way
    SIGN_ID=${TX_SIGN_ID:-}; INSTALLER_ID=${TX_INSTALLER_ID:-}; PROFILE=${TX_NOTARY_PROFILE:-textura-notary}
    why=""
    if [ "${TX_SIGN:-}" = 0 ]; then why="TX_SIGN=0"
    else
        ids=$(security find-identity -v 2>/dev/null || true)
        pick() { printf '%s\n' "$ids" | sed -n "s/^.*\"\($1: .*\)\"\$/\1/p" | head -n 1; }
        has() { [ -n "$1" ] && printf '%s\n' "$ids" | grep -qF "\"$1\""; }
        [ -n "$SIGN_ID" ] || SIGN_ID=$(pick "Developer ID Application")
        [ -n "$INSTALLER_ID" ] || INSTALLER_ID=$(pick "Developer ID Installer")
        if ! has "$SIGN_ID"; then why="no Developer ID Application identity${SIGN_ID:+ \"$SIGN_ID\"} in the keychain"
        elif ! has "$INSTALLER_ID"; then
            why="no Developer ID Installer identity${INSTALLER_ID:+ \"$INSTALLER_ID\"} in the keychain"
        elif ! again 3 10 notary history --keychain-profile "$PROFILE" >/dev/null 2>&1; then
            why="no usable notarytool profile \"$PROFILE\" (xcrun notarytool store-credentials)"
        fi
    fi
    if [ -n "$why" ]; then
        [ "${TX_SIGN:-}" = 1 ] && die "TX_SIGN=1, but $why"
        echo "plugin_pack: NOT SIGNING ($why): the bundles are signed ad hoc, the .pkg is unsigned"
        SIGN_ID=""; INSTALLER_ID=""
    else
        echo "plugin_pack: signing with \"$SIGN_ID\" and \"$INSTALLER_ID\", notarizing with \"$PROFILE\""
    fi
}

sign_bundle() {   # BUNDLE: any inner Mach-O first (deepest first), then the bundle; Developer ID or ad hoc
    b=$1
    if [ -n "$SIGN_ID" ]; then set -- --force --options runtime --timestamp --sign "$SIGN_ID"
    else set -- --force --sign -; fi
    main=$b/Contents/MacOS/$(/usr/libexec/PlistBuddy -c "Print :CFBundleExecutable" "$b/Contents/Info.plist")
    find "$b/Contents" -type f ! -path "$main" | awk -F/ '{ print NF " " $0 }' | sort -rn | cut -d' ' -f2- |
    while IFS= read -r f; do
        if file -b "$f" | grep -q "Mach-O"; then again 3 15 codesign "$@" "$f"; fi
    done
    again 3 15 codesign "$@" "$b"
    codesign --verify --deep --strict "$b"
}

notarize() {   # FILE: submitted to Apple and waited for; dies (with Apple's log) unless it is Accepted. A failed
    # upload is submitted again, a wait that dropped is picked up again by the submission's id (up to 4 rounds); an
    # Invalid or Rejected verdict ends it at once
    nid=""; k=0
    while :; do
        k=$((k + 1))
        if [ -z "$nid" ]; then
            out=$(notary submit "$1" --keychain-profile "$PROFILE" --wait --timeout 40m 2>&1) || true
            printf '%s\n' "$out" | grep -q "Successfully uploaded" &&
                nid=$(printf '%s\n' "$out" | sed -n 's/^ *id: //p' | tail -n 1)
        else
            out=$(notary wait "$nid" --keychain-profile "$PROFILE" --timeout 40m 2>&1) || true
        fi
        printf '%s\n' "$out"
        printf '%s\n' "$out" | grep -q "status: Accepted" && return 0
        printf '%s\n' "$out" | grep -qE "status: (Invalid|Rejected)" && break
        [ "$k" -lt 4 ] || break
        echo "plugin_pack: $(basename "$1"): no verdict yet (round $k${nid:+, id $nid}), again in 30 s" >&2; sleep 30
    done
    if [ -n "$nid" ]; then notary log "$nid" --keychain-profile "$PROFILE" >&2 || true; fi
    die "Apple did not accept $(basename "$1")"
}

macos() {
    B=${1:-$ROOT/build/plugin}/bundles; O=${2:-$ROOT/build/plugin/pkg}
    for e in clap vst3 component; do [ -d "$B/Textura.$e" ] || die "no Textura.$e in $B (make plugin)"; done
    mkdir -p "$O"; O=$(cd "$O" && pwd)
    N=textura-plugin-macos-universal
    V=$(sed -n 's/^TXP_VERSION:STRING=//p' "$B/../CMakeCache.txt"); V=${V:-0.0.0}
    sign_setup
    rm -f "${O:?}/$N.pkg" "${O:?}/$N.zip"
    S=$O/_mac; rm -rf "${S:?}"; mkdir -p "$S/Textura"
    notices "$S/Textura" macos
    for x in CLAP:clap VST3:vst3 Components:component; do
        d=${x%%:*}; e=${x#*:}; t=$S/Textura/$d/Textura.$e
        mkdir -p "$S/Textura/$d"
        ditto "$B/Textura.$e" "$t"
        mkdir -p "$t/Contents/Resources"
        cp "$S/Textura/LICENSE.txt" "$S/Textura/OFL-InterTight.txt" "$S/Textura/THIRD-PARTY-NOTICES.txt" \
            "$t/Contents/Resources/"
        lipo -archs "$t/Contents/MacOS/Textura" | grep -q "x86_64 arm64" || die "Textura.$e is not universal"
        sign_bundle "$t"
    done
    {
        echo "Textura plugin for macOS 11 or newer (Apple silicon and Intel)"
        echo
        echo "The installer ($N.pkg) puts the three formats into your own Library, no administrator"
        echo "password:"
        echo "  ~/Library/Audio/Plug-Ins/CLAP/Textura.clap"
        echo "  ~/Library/Audio/Plug-Ins/VST3/Textura.vst3"
        echo "  ~/Library/Audio/Plug-Ins/Components/Textura.component     (Audio Unit hosts)"
        echo
        if [ -z "$SIGN_ID" ]; then
            echo "The installer is not signed: open it once from System Settings > Privacy & Security > Open Anyway."
            echo
        fi
        echo "By hand from this zip: copy each bundle into the folder of the same name above, then"
        if [ -z "$SIGN_ID" ]; then
            echo "  xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/*/Textura.*   (the files are not signed)"
        fi
        echo "  killall -9 AudioComponentRegistrar      (makes the Audio Unit visible at once)"
        echo "and rescan in your DAW. To remove the plugin, delete the three bundles."
    } > "$S/Textura/INSTALL.txt"
    (cd "$S" && ditto -c -k --norsrc --noextattr --noacl --keepParent Textura "$O/$N.zip")

    # the installer (as Frodhes'): one component package a format (not relocatable: Installer must not "update" a
    # copy of the bundle it finds elsewhere), a distribution that installs into the user's home only
    P=$S/pkg; mkdir -p "$P/res" "$P/au-scripts"
    printf '#!/bin/sh\nkillall -9 AudioComponentRegistrar >/dev/null 2>&1\nexit 0\n' > "$P/au-scripts/postinstall"
    chmod +x "$P/au-scripts/postinstall"
    for x in CLAP:clap VST3:vst3 Components:component; do
        d=${x%%:*}; e=${x#*:}
        mkdir -p "$P/root-$e"; ditto "$S/Textura/$d/Textura.$e" "$P/root-$e/Textura.$e"
        pkgbuild --analyze --root "$P/root-$e" "$P/$e.plist" >/dev/null
        plutil -replace 0.BundleIsRelocatable -bool NO "$P/$e.plist"
        set -- --root "$P/root-$e" --component-plist "$P/$e.plist" --identifier "$ID.$e" --version "$V" \
            --install-location "/Library/Audio/Plug-Ins/$d"
        if [ "$e" = component ]; then set -- "$@" --scripts "$P/au-scripts"; fi
        pkgbuild "$@" "$P/$e.pkg" >/dev/null
    done
    cp "$S/Textura/LICENSE.txt" "$P/res/LICENSE.txt"
    cp "$S/Textura/INSTALL.txt" "$P/res/README.txt"
    cat > "$P/dist.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
    <title>Textura</title>
    <license file="LICENSE.txt"/>
    <readme file="README.txt"/>
    <domains enable_anywhere="false" enable_currentUserHome="true" enable_localSystem="false"/>
    <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>
    <os-version min="11.0"/>
    <choices-outline>
        <line choice="clap"/>
        <line choice="vst3"/>
        <line choice="component"/>
    </choices-outline>
    <choice id="clap" title="CLAP" description="Textura.clap into ~/Library/Audio/Plug-Ins/CLAP"><pkg-ref id="$ID.clap"/></choice>
    <choice id="vst3" title="VST3" description="Textura.vst3 into ~/Library/Audio/Plug-Ins/VST3"><pkg-ref id="$ID.vst3"/></choice>
    <choice id="component" title="Audio Unit" description="Textura.component into ~/Library/Audio/Plug-Ins/Components"><pkg-ref id="$ID.component"/></choice>
    <pkg-ref id="$ID.clap" version="$V" onConclusion="none">clap.pkg</pkg-ref>
    <pkg-ref id="$ID.vst3" version="$V" onConclusion="none">vst3.pkg</pkg-ref>
    <pkg-ref id="$ID.component" version="$V" onConclusion="none">component.pkg</pkg-ref>
</installer-gui-script>
EOF
    set -- --distribution "$P/dist.xml" --resources "$P/res" --package-path "$P"
    if [ -n "$INSTALLER_ID" ]; then set -- "$@" --sign "$INSTALLER_ID" --timestamp; fi
    again 3 15 productbuild "$@" "$O/$N.pkg" >/dev/null

    if [ -n "$SIGN_ID" ]; then   # notarized and stapled: the .pkg, then the zip's bundles (the zip made again)
        notarize "$O/$N.pkg"
        again 6 20 xcrun stapler staple "$O/$N.pkg"   # (the ticket can take a while to reach Apple's CDN)
        notarize "$O/$N.zip"
        for x in CLAP/Textura.clap VST3/Textura.vst3 Components/Textura.component; do
            again 6 20 xcrun stapler staple "$S/Textura/$x"
        done
        rm -f "${O:?}/$N.zip"
        (cd "$S" && ditto -c -k --norsrc --noextattr --noacl --keepParent Textura "$O/$N.zip")
        # checked as a user gets them: Gatekeeper on the .pkg and on every bundle of the zip, each signed with the
        # hardened runtime, timestamped and stapled
        pkgutil --check-signature "$O/$N.pkg"
        spctl -a -vv -t install "$O/$N.pkg"
        again 3 20 xcrun stapler validate "$O/$N.pkg"
        C=$S/check; mkdir -p "$C"; ditto -x -k "$O/$N.zip" "$C"
        for x in CLAP/Textura.clap VST3/Textura.vst3 Components/Textura.component; do
            codesign --verify --deep --strict --verbose=1 "$C/Textura/$x"
            i=$(codesign -dv --verbose=2 "$C/Textura/$x" 2>&1)
            printf '%s\n' "$i" | grep -q "flags=.*(runtime)" || die "$x: no hardened runtime"
            printf '%s\n' "$i" | grep -q "^Timestamp=" || die "$x: no secure timestamp"
            again 3 20 xcrun stapler validate "$C/Textura/$x"
            spctl -a -vv -t open --context context:primary-signature "$C/Textura/$x"
        done
    fi
    rm -rf "${S:?}"
    ls -l "$O/$N.pkg" "$O/$N.zip"
    if [ -z "$SIGN_ID" ]; then echo "plugin_pack: the macOS packages are NOT signed or notarized"; fi
}

windows() {
    B=${1:-$ROOT/build/plugin/win-x86_64}/bundles; O=${2:-$ROOT/build/plugin/pkg}
    [ -f "$B/CLAP/Textura.clap" ] && [ -f "$B/VST3/Textura.vst3/Contents/x86_64-win/Textura.vst3" ] ||
        die "no Windows bundles in $B (tools/plugin_win.sh build)"
    mkdir -p "$O"; O=$(cd "$O" && pwd)
    S=$O/_win; rm -rf "$S"; mkdir -p "$S/Textura/CLAP" "$S/Textura/VST3"
    notices "$S/Textura" windows
    cp "$B/CLAP/Textura.clap" "$S/Textura/CLAP/"
    mkdir -p "$S/Textura/VST3/Textura.vst3/Contents/x86_64-win" "$S/Textura/VST3/Textura.vst3/Contents/Resources"
    cp "$B/VST3/Textura.vst3/Contents/x86_64-win/Textura.vst3" "$S/Textura/VST3/Textura.vst3/Contents/x86_64-win/"
    cp "$S/Textura/LICENSE.txt" "$S/Textura/OFL-InterTight.txt" "$S/Textura/THIRD-PARTY-NOTICES.txt" \
        "$S/Textura/VST3/Textura.vst3/Contents/Resources/"
    cat > "$S/Textura/INSTALL.txt" <<'EOF'
Textura plugin for Windows 10 or newer (x64)

Copy the formats your DAW uses (no installer, nothing else needed):
  CLAP\Textura.clap    into  C:\Program Files\Common Files\CLAP\
                       (or, for you only: %LOCALAPPDATA%\Programs\Common\CLAP\)
  VST3\Textura.vst3    the whole folder, into  C:\Program Files\Common Files\VST3\
Then rescan in your DAW. To remove the plugin, delete what you copied.
The files are not code-signed: if Windows marks them as downloaded, right-click each, Properties, Unblock.
EOF
    zipdir "$S" Textura "$O/textura-plugin-windows-x64.zip"
    rm -rf "$S"
    ls -l "$O/textura-plugin-windows-x64.zip"
}

linux() {
    B=${1:-$ROOT/build/plugin/linux-x86_64}/bundles; O=${2:-$ROOT/build/plugin/pkg}
    A=""
    for a in x86_64 aarch64; do if [ -f "$B/Textura.vst3/Contents/$a-linux/Textura.so" ]; then A=$a; fi; done
    [ -f "$B/Textura.clap" ] && [ -n "$A" ] || die "no Linux bundles in $B (tools/plugin_linux.sh build)"
    mkdir -p "$O"; O=$(cd "$O" && pwd)
    S=$O/_linux-$A; rm -rf "$S"; mkdir -p "$S/Textura"
    notices "$S/Textura" linux
    cp "$B/Textura.clap" "$S/Textura/"
    mkdir -p "$S/Textura/Textura.vst3/Contents/$A-linux" "$S/Textura/Textura.vst3/Contents/Resources"
    cp "$B/Textura.vst3/Contents/$A-linux/Textura.so" "$S/Textura/Textura.vst3/Contents/$A-linux/"
    cp "$S/Textura/LICENSE.txt" "$S/Textura/OFL-InterTight.txt" "$S/Textura/THIRD-PARTY-NOTICES.txt" \
        "$S/Textura/Textura.vst3/Contents/Resources/"
    cat > "$S/Textura/INSTALL.txt" <<EOF
Textura plugin for Linux $A (glibc 2.31 or newer: Ubuntu 20.04, Debian 11, Fedora 32 and later; X11 or XWayland)

  cp Textura.clap ~/.clap/            (or /usr/lib/clap/ for everyone)
  cp -R Textura.vst3 ~/.vst3/         (or /usr/lib/vst3/ for everyone)
Then rescan in your DAW. To remove the plugin, delete what you copied.
EOF
    zipdir "$S" Textura "$O/textura-plugin-linux-$A.zip"
    rm -rf "$S"
    ls -l "$O/textura-plugin-linux-$A.zip"
}

case ${1:-} in
macos) shift; macos "$@" ;;
windows) shift; windows "$@" ;;
linux) shift; linux "$@" ;;
*) sed -n '3,23p' "$0"; exit 2 ;;
esac
