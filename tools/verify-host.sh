#!/usr/bin/env bash
# Fast freestanding C regression tests. No kernel/VM or generated headers needed.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cc="${CC:-gcc}"
flags=(-std=gnu11 -O2 -ffreestanding -fno-builtin -Wall -Wextra -Werror -Ikernel/include)
for lane in BIOS UEFI; do
    "$cc" "${flags[@]}" "-DLIMITLESS_X64_${lane}_KERNEL=1" \
        tests/host/capability_test.c kernel/arch/x86_64/capability.c \
        kernel/arch/x86_64/principal.c -o "$work/capability-$lane"
    "$work/capability-$lane"
done
"$cc" "${flags[@]}" -DLIMITLESS_X64_UEFI_KERNEL=1 \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    tests/host/auth_record_test.c -o "$work/auth-record"
"$work/auth-record"
"$cc" "${flags[@]}" -DLIMITLESS_X64_UEFI_KERNEL=1 \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    tests/host/native_app_policy_test.c -o "$work/native-app-policy"
"$work/native-app-policy"
"$cc" "${flags[@]}" -DLIMITLESS_X64_UEFI_KERNEL=1 \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    tests/host/native_app_descriptor_test.c -o "$work/native-app-descriptor"
"$work/native-app-descriptor"
