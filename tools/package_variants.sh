#!/bin/sh
# Package all Debug/Release build variants under kext/build/<os>-<variant>
# into dist/ zip archives with a SHA256 manifest.
# Usage: sh tools/package_variants.sh
set -eu
cd "$(dirname "$0")/.."
DIST="$PWD/dist"
mkdir -p "$DIST"
rm -f "$DIST"/AirportMtk7922-*.zip "$DIST"/SHA256SUMS.txt "$DIST"/MANIFEST.txt

pick_zip() {
    command -v zip >/dev/null 2>&1 || { echo "zip not found" >&2; exit 1; }
}
pick_zip

for os in sonoma sequoia sequoia-awdl tahoe; do
    for variant in Release Debug; do
        kext="kext/build/${os}-${variant}/AirportMtk7922.kext"
        if [ ! -x "$kext/Contents/MacOS/AirportMtk7922" ]; then
            echo "skip (not built): $kext" >&2
            continue
        fi
        name="AirportMtk7922-${os}-${variant}.zip"
        (
            cd "kext/build/${os}-${variant}"
            COPYFILE_DISABLE=1 zip -qry -X "$DIST/$name" AirportMtk7922.kext -x '*.DS_Store'
        )
    done
done

(
    cd "$DIST"
    shasum -a 256 AirportMtk7922-*.zip > SHA256SUMS.txt
)
{
    echo "AirportMtk7922 Debug/Release packages"
    echo "generated: $(date '+%F %T')"
    echo
    for os in sonoma sequoia sequoia-awdl tahoe; do
        for variant in Release Debug; do
            kext="kext/build/${os}-${variant}/AirportMtk7922.kext"
            [ -x "$kext/Contents/MacOS/AirportMtk7922" ] || continue
            exe="$kext/Contents/MacOS/AirportMtk7922"
            printf '%-34s binary_sha256=%s bytes=%s\n' \
                "${os}-${variant}" \
                "$(shasum -a 256 "$exe" | awk '{print $1}')" \
                "$(wc -c < "$exe" | tr -d ' ')"
        done
    done
} > "$DIST/MANIFEST.txt"

echo "packaged:"
ls -lh "$DIST"/AirportMtk7922-*.zip "$DIST"/SHA256SUMS.txt "$DIST"/MANIFEST.txt
