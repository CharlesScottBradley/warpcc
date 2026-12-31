#!/usr/bin/env bash
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
#
# Download and SHA-256-verify the official upstream rysana-os/ftlc binary
# matching src/version.h (or --version) against upstream checksums.txt.
#
# Usage:
#   scripts/sync_ftlc.sh [--version <tag>] [--target <a64-macos|a64-linux|x64-linux>]
#                        [--out <path>] [--with-ts] [--print-version]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
VERSION_H="${REPO_ROOT}/src/version.h"

VERSION=""
TARGET=""
OUT_PATH="${PREFIX:-${HOME}/.ftlc}/bin/ftlc"
WITH_TS=0
PRINT_ONLY=0

while [ $# -gt 0 ]; do
  case "$1" in
    --version)       VERSION="$2"; shift 2 ;;
    --target)        TARGET="$2"; shift 2 ;;
    --out)           OUT_PATH="$2"; shift 2 ;;
    --with-ts)       WITH_TS=1; shift 1 ;;
    --print-version) PRINT_ONLY=1; shift 1 ;;
    -h|--help)
      sed -n '1,12p' "$0"
      exit 0
      ;;
    *)
      echo "ERROR: unknown argument: $1" >&2
      exit 2
      ;;
  esac
done

if [ -z "${VERSION}" ]; then
  if [ ! -f "${VERSION_H}" ]; then
    echo "ERROR: version header not found: ${VERSION_H}" >&2
    exit 1
  fi
  VERSION="$(sed -n 's/.*ftlc_public_version = "\([^"]*\)".*/\1/p' "${VERSION_H}")"
  if [ -z "${VERSION}" ]; then
    echo "ERROR: failed to parse ftlc_public_version from ${VERSION_H}" >&2
    exit 1
  fi
fi

if [ "${PRINT_ONLY}" -eq 1 ]; then
  echo "${VERSION}"
  exit 0
fi

if [ -z "${TARGET}" ]; then
  HOST_OS="$(uname -s)"
  HOST_ARCH="$(uname -m)"
  case "${HOST_OS}:${HOST_ARCH}" in
    Darwin:arm64)            TARGET="a64-macos" ;;
    Linux:aarch64|Linux:arm64) TARGET="a64-linux" ;;
    Linux:x86_64|Linux:amd64)  TARGET="x64-linux" ;;
    *)
      echo "ERROR: unsupported host platform ${HOST_OS}:${HOST_ARCH}" >&2
      exit 1
      ;;
  esac
fi

BIN_NAME="ftlc-${TARGET}"
BASE_URL="https://github.com/rysana-os/ftlc/releases/download/${VERSION}"
TMPD="$(mktemp -d)"
trap 'rm -rf "${TMPD}"' EXIT

verify_and_install() {
  local bin_name="$1"
  local dest="$2"
  echo "Downloading official FTLC ${VERSION} (${bin_name}) -> ${dest}"
  curl -fsSL --retry 3 --retry-delay 2 "${BASE_URL}/${bin_name}" -o "${TMPD}/${bin_name}"
  local exp got
  exp="$(awk -v name="${bin_name}" '{sub(/^[*]/, "", $2); sub(/^\.\//, "", $2); if ($2 == name) print $1}' "${TMPD}/checksums.txt")"
  if ! [[ "${exp}" =~ ^[0-9a-fA-F]{64}$ ]]; then
    echo "ERROR: missing or invalid SHA-256 entry for ${bin_name} in checksums.txt" >&2
    exit 1
  fi
  if command -v sha256sum >/dev/null 2>&1; then
    got="$(sha256sum "${TMPD}/${bin_name}" | awk '{print $1}')"
  else
    got="$(shasum -a 256 "${TMPD}/${bin_name}" | awk '{print $1}')"
  fi
  if [ "${exp}" != "${got}" ]; then
    echo "ERROR: SHA-256 mismatch for ${bin_name}: expected=${exp} got=${got}" >&2
    exit 1
  fi
  mkdir -p "$(dirname "${dest}")"
  install -m 755 "${TMPD}/${bin_name}" "${dest}"
  echo "Verified ${bin_name} (${exp}) -> ${dest}"
}

curl -fsSL --retry 3 --retry-delay 2 "${BASE_URL}/checksums.txt" -o "${TMPD}/checksums.txt"
verify_and_install "ftlc-${TARGET}" "${OUT_PATH}"
if [ "${WITH_TS}" -eq 1 ]; then
  verify_and_install "ftl-ts-${TARGET}" "$(dirname "${OUT_PATH}")/ftl-ts"
fi
