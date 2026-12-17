#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Prepare a disposable EDK2 workspace without modifying the input checkout.
set -euo pipefail

here=$(dirname "$(realpath "$0")")
src=$(realpath "${1:?provide an initialized MrChromebox EDK2 checkout}")
out=$(realpath -m "${2:?provide a new workspace directory}")
case ${3:?specify 7, 31 or 32} in
	7)  series=("$here"/edk2/0[0-3]-*.patch) ;;
	31) series=("$here"/edk2/0[1-7]-*.patch) ;;
	32) series=("$here"/edk2/0[1-8]-*.patch) ;;
	*) exit 2 ;;
esac
test "$(git -C "$src" rev-parse HEAD)" = 57642656c3ddc5d55aeb2e8c3fb86c81276da4a7
git -C "$src" diff --quiet HEAD --ignore-submodules=none
mkdir "$out"
git -C "$src" ls-files --recurse-submodules -z |
	rsync -a --from0 --files-from=- "$src/" "$out/mrchromebox/"
cp "$here/build-edk2.sh" "$out/"
cd "$out/mrchromebox"
# Keep the patch files in LF format and restore upstream CRLF on checkout.
git init -q
echo '* text eol=crlf' > .git/info/attributes
sed -n 's|^--- a/||p' "${series[@]}" | sort -u > "$out/inputs"
git add -f --pathspec-from-file="$out/inputs"
for patch in "${series[@]}"; do
	git apply --index "$patch"
done
magick -background None "$here/../../Documentation/coreboot_logo.bmp" \
	BMP3:MdeModulePkg/Logo/Logo.bmp
echo "6e5a6722955e4f78d947654630f27ff833703fbc04776ffed963c96617f6bb2a  MdeModulePkg/Logo/Logo.bmp" |
	sha256sum --check
