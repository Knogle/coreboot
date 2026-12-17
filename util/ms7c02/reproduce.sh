#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Replay the qualified V37 build. Never modify the source checkout or flash.
set -euo pipefail
umask 077

root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
out=$(realpath -m "${1:?supply a new output directory}")
vendor=$(realpath "${2:?supply E7B86AMS.1J5 or its extracted directory}")
fallback=$(realpath "${3:?supply the V7 UEFIPAYLOAD.fd}")
vboot=$(realpath "${VBOOT_SOURCE_DIR:-$root/3rdparty/vboot}")
sdk=$(realpath "${XGCCPATH:-$root/util/crossgcc/xgcc/bin}")
base=8a27e015824402bae3cc0e6092316a20452e12db
history=$(realpath "${MS7C02_HISTORY:-$root}")

# The CBFS config records Kconfig option order and the original board ID.
# Replay the last source revision with that layout, including its defconfig.
source_rev=3d8b1739a36eaac79f1f1f2e841dcb711f0bc060
if ! git -C "$root" cat-file -e "$source_rev^{commit}" 2>/dev/null; then
	echo "V37 replay requires the full review branch history through $source_rev" >&2
	exit 1
fi
vb=$(git -C "$root" rev-parse "$source_rev:3rdparty/vboot")
if ! git -C "$history" cat-file -e "$base^{commit}" 2>/dev/null; then
	echo 'Set MS7C02_HISTORY to a local clone of the original GitLab port.' >&2
	exit 1
fi
test "$(git -C "$history" rev-parse "$base:3rdparty/vboot")" = "$vb"
git -C "$vboot" cat-file -e "$vb^{commit}"

verify() {
	printf '%s  %s\n' "$1" "$2" | sha256sum --check
}

# EDK2 records workspace paths. Keep the two build profiles separate.
case $(sha256sum < "$fallback" | cut -d' ' -f1) in
7618c3b3f6691dd2e9c8f90a85d86eb33ae2258bb99b765b46fe57faa77cd062)
	profile=reference
	raw=663ab0658c3eebd3b59dd9ac27404dc4a2f80a1d0c9fcf17efbe47d426c24978
	upper=b1a3f0c2fbd21455884dfd7d1874eb4afadb2506f2058012462ca5f06cf22426
	;;
8141f5f359ec1d1d87ddb299abf307ac302ad8d5bf234e92063ce2d690422410)
	profile=portable
	raw=6ffc1c87151c77863bca63a58c0a5ffdd49ef6db80f7f6667469f8ad8129e284
	upper=d8ad7fe24a75b9e1da8a530c97bf6065223a9eb05c72597e75a38b7e9c901203
	;;
*)
	echo 'Unknown V7 payload. Check the EDK2 workspace and toolchain.' >&2
	exit 1
	;;
esac

# genbuild_h.sh takes the date, revision and tree from HEAD. The original
# measurements used the GitLab commit with local changes applied on top.
mkdir "$out"
printf 'source=%s\nmetadata=%s\nvboot=%s\n' "$source_rev" "$base" "$vb" > "$out/revisions"
echo "profile=$profile" >> "$out/revisions"
git clone -q --local --no-hardlinks --no-checkout "$root" "$out/work"
cd "$out/work"
if ! git cat-file -e "$base^{commit}" 2>/dev/null; then
	git fetch -q --no-tags --no-recurse-submodules "$history" "$base"
fi
git checkout -q --detach "$base"
git diff --no-ext-diff "$base" "$source_rev" -- src configs | git apply -
git clone -q --local --no-hardlinks --no-checkout "$vboot" 3rdparty/vboot
git -C 3rdparty/vboot checkout -q --detach "$vb"
cp "$fallback" UEFIPAYLOAD.fd
export CCACHE_DISABLE=1
opts=(XGCCPATH="$sdk/" UPDATED_SUBMODULES=1 KERNELVERSION=)
if [[ -d $vendor ]]; then
	mkdir blobs
	cp "$vendor"/{amdfw,MSI_ID,MSI_TOP}.bin blobs/
	# Check the staged regions independently of the local manifest.
	verify 18df894aae6c19fd4d084bb1c87251f5786538fe422c6b341c27ce5225fce81c blobs/amdfw.bin
	verify 50f5100b0689e82e16ad50a27f0ec56aa5b980b22501ca13d0aa74ebb56a8343 blobs/MSI_ID.bin
	verify 404ea2f573a026aa0a1db36a31f26349edbe3789b2a1f81dbfcf94478b46a148 blobs/MSI_TOP.bin
	opts+=(VERMEER_VENDOR_IMAGE=blobs)
else
	cp "$vendor" E7B86AMS.1J5
	verify 47e536fd5dde7756979b24865313986138b826c20075697876a4dcd931df8d0d E7B86AMS.1J5
fi
make "${opts[@]}" defconfig KBUILD_DEFCONFIG=configs/config.msi_ms7c02
make -j"${JOBS:-16}" "${opts[@]}"
verify "$raw" build/coreboot.rom

# cbfstool offsets are relative to the COREBOOT region in the upper bank.
python3 -c 'import sys; sys.stdout.buffer.write(b"\xff" * 0x200000)' > "$out/empty"
cp build/coreboot.rom "$out/upper.rom"
for slot in a:0x1cf000 b:0x3df000; do
	build/cbfstool "$out/upper.rom" add -r COREBOOT -n "fallback/update-${slot%:*}" \
		-t raw -b "${slot#*:}" -f "$out/empty"
done
verify "$upper" "$out/upper.rom"
echo "Verified $profile upper bank (16 MiB only)"
