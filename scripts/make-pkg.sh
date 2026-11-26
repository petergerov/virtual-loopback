#!/bin/sh
# Build build/VirtualLoopback-<version>.pkg and .dmg from a built driver bundle.
#
#   scripts/make-pkg.sh build/VirtualLoopback.driver
#
# Optional environment:
#   INSTALLER_ID    "Developer ID Installer: …" identity to sign the .pkg (needed for Gatekeeper)
#   NOTARY_PROFILE  notarytool keychain profile; when set, the .pkg is notarized and stapled
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
drv=${1:-"$root/build/VirtualLoopback.driver"}
VERSION=${VERSION:-1.0.0}
BUNDLE_ID=${BUNDLE_ID:-io.github.virtual-loopback.driver}
out="$root/build"
work="$out/pkgwork"
pkg="$out/VirtualLoopback-$VERSION.pkg"
dmg="$out/VirtualLoopback-$VERSION.dmg"

[ -d "$drv" ] || { echo "No driver at $drv — run 'make' first." >&2; exit 1; }
codesign --verify --strict "$drv"

rm -rf "$work"; mkdir -p "$work/root/Library/Audio/Plug-Ins/HAL" "$work/scripts" "$work/dmg"
ditto "$drv" "$work/root/Library/Audio/Plug-Ins/HAL/VirtualLoopback.driver"

cat > "$work/scripts/preinstall" <<'SH'
#!/bin/sh
rm -rf /Library/Audio/Plug-Ins/HAL/VirtualLoopback.driver
exit 0
SH
{ echo '#!/bin/sh'; sed -n '/^launchctl/,$p' "$here/restart-coreaudio.sh"; echo 'exit 0'; } > "$work/scripts/postinstall"
chmod +x "$work/scripts/preinstall" "$work/scripts/postinstall"

# Never relocate: without this, Installer may "upgrade" a stray copy of the bundle elsewhere on disk.
pkgbuild --analyze --root "$work/root" "$work/components.plist" >/dev/null
plutil -replace 0.BundleIsRelocatable -bool NO "$work/components.plist"

pkgbuild --root "$work/root" --component-plist "$work/components.plist" --scripts "$work/scripts" \
         --identifier "$BUNDLE_ID.pkg" --version "$VERSION" --install-location / "$work/component.pkg" >/dev/null

cat > "$work/distribution.xml" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
    <title>Virtual Loopback $VERSION</title>
    <options customize="never" require-scripts="false" hostArchitectures="arm64,x86_64"/>
    <domains enable_localSystem="true"/>
    <allowed-os-versions><os-version min="11.0"/></allowed-os-versions>
    <choices-outline><line choice="default"><line choice="driver"/></line></choices-outline>
    <choice id="default"/>
    <choice id="driver" visible="false"><pkg-ref id="$BUNDLE_ID.pkg"/></choice>
    <pkg-ref id="$BUNDLE_ID.pkg" version="$VERSION" onConclusion="none">component.pkg</pkg-ref>
</installer-gui-script>
XML

productbuild --distribution "$work/distribution.xml" --package-path "$work" "$work/unsigned.pkg" >/dev/null
if [ -n "${INSTALLER_ID:-}" ]; then
    productsign --sign "$INSTALLER_ID" --timestamp "$work/unsigned.pkg" "$pkg"
else
    mv "$work/unsigned.pkg" "$pkg"
    echo "note: .pkg is unsigned (set INSTALLER_ID to sign it)"
fi

if [ -n "${NOTARY_PROFILE:-}" ]; then
    xcrun notarytool submit "$pkg" --keychain-profile "$NOTARY_PROFILE" --wait
    xcrun stapler staple "$pkg"
fi

cp "$pkg" "$work/dmg/"
cp "$here/uninstall.sh" "$work/dmg/Uninstall Virtual Loopback.command"
cp "$here/restart-coreaudio.sh" "$work/dmg/.restart-coreaudio.sh"
sed -i '' 's#^here=.*#here=$(cd "$(dirname "$0")" \&\& pwd)#' "$work/dmg/Uninstall Virtual Loopback.command"
sed -i '' 's#"\$here/restart-coreaudio.sh"#"$here/.restart-coreaudio.sh"#g' "$work/dmg/Uninstall Virtual Loopback.command"
# Double-clicked from Finder it runs without sudo; re-exec itself with sudo in that case.
sed -i '' '2a\
[ "$(id -u)" -eq 0 ] || exec sudo "$0" "$@"
' "$work/dmg/Uninstall Virtual Loopback.command"
[ -f "$root/README.md" ] && cp "$root/README.md" "$work/dmg/README.md"
rm -f "$dmg"
hdiutil create -quiet -volname "Virtual Loopback $VERSION" -srcfolder "$work/dmg" -fs HFS+ -format UDZO "$dmg"

echo "Built $pkg"
echo "Built $dmg"
