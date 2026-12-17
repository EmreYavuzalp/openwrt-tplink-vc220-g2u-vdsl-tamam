#!/bin/sh
# Build GCC libgcc soft-fp routines as a non-PIC MIPS32r2 BE relocatable object
# so ecnt_dmt_shim.ko can export IEEE-754 soft-float helpers to runtime DMT PHY.
set -eu

OUT_O="${1:?Usage: build_softfp.sh <out.o>}"
GCC_BIN="${GCC_BIN:-mips-openwrt-linux-musl-gcc}"
AR_BIN="${AR_BIN:-mips-openwrt-linux-musl-ar}"
LD_BIN="${LD_BIN:-mips-openwrt-linux-musl-ld}"
TOOLCHAIN_BUILD_DIR="${TOOLCHAIN_BUILD_DIR:-}"

LIBGCC_SRC=""
if [ -n "$TOOLCHAIN_BUILD_DIR" ]; then
    SFP_DIR="$(find "$TOOLCHAIN_BUILD_DIR" -maxdepth 4 -type d -name soft-fp 2>/dev/null | head -n 1)"
    [ -n "$SFP_DIR" ] && LIBGCC_SRC="$(dirname "$SFP_DIR")"
fi
if [ -z "$LIBGCC_SRC" ] || [ ! -d "$LIBGCC_SRC/soft-fp" ]; then
    echo "ERROR: GCC soft-fp directory not found under '$TOOLCHAIN_BUILD_DIR'" >&2
    exit 1
fi

SFP_TMP="$(dirname "$OUT_O")/softfp_build"
rm -rf "$SFP_TMP"
mkdir -p "$SFP_TMP"
GCC_ROOT="$(dirname "$LIBGCC_SRC")"

SFP_SRCS="adddf3 addsf3 divdf3 divsf3 eqdf2 eqsf2 extendsfdf2 fixdfsi fixsfsi fixunsdfsi fixunssfsi floatsidf floatsisf floatunsidf floatunsisf gedf2 gesf2 ledf2 lesf2 muldf3 mulsf3 subdf3 subsf3 truncdfsf2"
SFP_OBJS=""
for f in $SFP_SRCS; do
    "$GCC_BIN" -mno-abicalls -fno-pic -msoft-float -mips32r2 -mtune=24kc -Os \
        -fno-stack-protector -fno-asynchronous-unwind-tables \
        -I"$SFP_TMP" -I"$LIBGCC_SRC/config/mips" -I"$LIBGCC_SRC/soft-fp" -I"$LIBGCC_SRC" -I"$GCC_ROOT/include" \
        -include "$LIBGCC_SRC/config/mips/sfp-machine.h" \
        -c "$LIBGCC_SRC/soft-fp/${f}.c" -o "$SFP_TMP/${f}.o"
    SFP_OBJS="$SFP_OBJS $SFP_TMP/${f}.o"
done

"$LD_BIN" -EB -r -o "$OUT_O" $SFP_OBJS
rm -rf "$SFP_TMP"
