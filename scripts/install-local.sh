#!/usr/bin/env bash
# NexKey - build from source and install into a prefix.
#
# This is the reliable way to get a working installation on a distribution whose
# packages do not match the prebuilt .deb: everything is linked against the
# libraries that are actually installed on the machine.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
prefix="/usr/local"
build_dir="${root}/build-local"
use_sudo=1
run_check=1

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix)
            prefix="${2:-}"
            shift 2
            ;;
        --build-dir)
            build_dir="${2:-}"
            shift 2
            ;;
        --no-sudo)
            use_sudo=0
            shift
            ;;
        --no-check)
            run_check=0
            shift
            ;;
        -h|--help)
            cat <<'USAGE'
Usage: scripts/install-local.sh [--prefix DIR] [--build-dir DIR] [--no-sudo]

Builds NexKey in Release mode and installs into /usr/local. Fcitx5 addon and
metadata files use the standard system directories selected by Fcitx5's CMake
configuration. No package metadata is installed, so dependencies are not
resolved by the package manager.

Run it once after editing the sources to replace an earlier installation.
USAGE
            exit 0
            ;;
        *)
            printf 'Unknown option: %s\n' "$1" >&2
            exit 2
            ;;
    esac
done

if [ "${use_sudo}" -eq 1 ] && [ "$(id -u)" -ne 0 ] && [ ! -w "${prefix}" ]; then
    install_prefix=(sudo)
else
    install_prefix=()
fi

printf '== configuring %s\n' "${build_dir}"
cmake -S "${root}" -B "${build_dir}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${prefix}" \
    -DFCITX_INSTALL_USE_FCITX_SYS_PATHS=ON \
    -DNEXKEY_BUILD_TESTS=OFF

printf '\n== building\n'
cmake --build "${build_dir}" --parallel "$(nproc 2>/dev/null || echo 2)"

printf '\n== installing into %s\n' "${prefix}"
"${install_prefix[@]}" cmake --install "${build_dir}"

# Older source installs placed Fcitx files under /usr/local, which can shadow
# the distro's Fcitx paths even when the current build uses Fcitx's system
# paths. Remove only NexKey's obsolete copies after the replacement is in.
printf '\n== removing obsolete Fcitx copies from /usr/local\n'
"${install_prefix[@]}" rm -f \
    /usr/local/lib/fcitx5/nexkey.so \
    /usr/local/share/fcitx5/addon/nexkey.conf \
    /usr/local/share/fcitx5/inputmethod/nexkey.conf

if [ "${run_check}" -eq 1 ] && [ -x "${root}/scripts/check-install.sh" ]; then
    printf '\n== checking the installation\n'
    "${root}/scripts/check-install.sh" --prefix "${prefix}" || true
fi

cat <<MESSAGE

Next steps:
  1. Restart Fcitx5 so it rescans the addon and input method directories:
       fcitx5 -d --replace
  2. Add NexKey in the input method list:
       fcitx5-configtool
  3. Switch to NexKey with the Fcitx5 trigger key (usually Control+space).

The configuration lives in ~/.config/nexkey/nexkey.conf.
To remove this installation again:
  sudo rm -rf ${prefix}/bin/nexkey ${prefix}/bin/nexkey-gui \\
              ${prefix}/share/fcitx5/addon/nexkey.conf \\
              ${prefix}/share/fcitx5/inputmethod/nexkey.conf \\
              ${prefix}/share/ibus/component/nexkey.xml
MESSAGE
