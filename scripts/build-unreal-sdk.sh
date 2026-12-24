#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly SCRIPT_DIR
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
readonly REPO_ROOT
readonly LIB_ROOT="${REPO_ROOT}/unreal/Plugins/PopgunSDK/Source/ThirdParty/popgun_ffi/lib"

usage() {
  printf 'Usage: %s [--debug|--release] [--universal]\n' "$0" >&2
  exit 2
}

main() {
  local profile="release"
  local cargo_flag="--release"
  local universal=0

  while [[ $# -gt 0 ]]; do
    case "$1" in
      --debug)
        profile="debug"
        cargo_flag=""
        shift
        ;;
      --release)
        profile="release"
        cargo_flag="--release"
        shift
        ;;
      --universal)
        universal=1
        shift
        ;;
      *)
        usage
        ;;
    esac
  done

  if ! command -v cargo >/dev/null 2>&1; then
    printf 'error: cargo is required to build sdk-ffi\n' >&2
    exit 1
  fi

  local uname_s
  uname_s="$(uname -s)"
  local uname_m
  uname_m="$(uname -m)"

  if [[ "${universal}" -eq 1 && "${uname_s}" != "Darwin" ]]; then
    printf 'error: --universal is only supported on macOS (Darwin)\n' >&2
    exit 1
  fi

  local target_base="${CARGO_TARGET_DIR:-${REPO_ROOT}/target}"
  local src_lib=""
  local dst_dir=""
  local dst_name=""
  local tmp_lib=""

  if [[ "${universal}" -eq 1 ]]; then
    if ! command -v lipo >/dev/null 2>&1; then
      printf 'error: lipo is required for --universal builds\n' >&2
      exit 1
    fi
    printf 'Building sdk-ffi (%s, universal arm64+x86_64) for Darwin...\n' "${profile}"
    local -a cargo_args=(build --manifest-path "${REPO_ROOT}/Cargo.toml" -p sdk-ffi)
    if [[ -n "${cargo_flag}" ]]; then
      cargo_args+=("${cargo_flag}")
    fi
    cargo "${cargo_args[@]}" --target aarch64-apple-darwin
    cargo "${cargo_args[@]}" --target x86_64-apple-darwin

    dst_dir="${LIB_ROOT}/Mac"
    dst_name="libpopgun_ffi.dylib"
    mkdir -p "${dst_dir}"
    tmp_lib="$(mktemp "${dst_dir}/.${dst_name}.XXXXXX")"
    trap 'rm -f "${tmp_lib:-}"' EXIT

    lipo -create \
      "${target_base}/aarch64-apple-darwin/${profile}/libpopgun_ffi.dylib" \
      "${target_base}/x86_64-apple-darwin/${profile}/libpopgun_ffi.dylib" \
      -output "${tmp_lib}"
  else
    printf 'Building sdk-ffi (%s) for %s/%s...\n' "${profile}" "${uname_s}" "${uname_m}"
    local -a cargo_args=(build --manifest-path "${REPO_ROOT}/Cargo.toml" -p sdk-ffi)
    if [[ -n "${cargo_flag}" ]]; then
      cargo_args+=("${cargo_flag}")
    fi
    cargo "${cargo_args[@]}"

    case "${uname_s}" in
      Darwin)
        src_lib="${target_base}/${profile}/libpopgun_ffi.dylib"
        dst_dir="${LIB_ROOT}/Mac"
        dst_name="libpopgun_ffi.dylib"
        ;;
      Linux)
        src_lib="${target_base}/${profile}/libpopgun_ffi.so"
        dst_dir="${LIB_ROOT}/Linux"
        dst_name="libpopgun_ffi.so"
        ;;
      MINGW*|MSYS*|CYGWIN*)
        src_lib="${target_base}/${profile}/popgun_ffi.dll"
        dst_dir="${LIB_ROOT}/Win64"
        dst_name="popgun_ffi.dll"
        ;;
      *)
        printf 'error: unsupported host OS: %s\n' "${uname_s}" >&2
        exit 1
        ;;
    esac

    if [[ ! -f "${src_lib}" ]]; then
      printf 'error: expected build artifact not found: %s\n' "${src_lib}" >&2
      exit 1
    fi

    mkdir -p "${dst_dir}"
    tmp_lib="$(mktemp "${dst_dir}/.${dst_name}.XXXXXX")"
    trap 'rm -f "${tmp_lib:-}"' EXIT
    cp "${src_lib}" "${tmp_lib}"
  fi

  if [[ "${uname_s}" == "Darwin" ]]; then
    install_name_tool -id "@rpath/libpopgun_ffi.dylib" "${tmp_lib}"
    if command -v codesign >/dev/null 2>&1; then
      codesign --force --sign - "${tmp_lib}" >/dev/null
    fi
  fi

  mv -f "${tmp_lib}" "${dst_dir}/${dst_name}"
  trap - EXIT
  printf 'Installed %s\n' "${dst_dir}/${dst_name}"
}

main "$@"
