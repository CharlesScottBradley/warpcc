#!/usr/bin/env bash
# MIT License, see LICENSE
# Copyright (c) 2026 Charles Scott Bradley
#
# Download and SHA-256-verify the official upstream rysana-os/ftlc binary
# matching src/version.h (or --version) against upstream checksums.txt.
#
# Usage:
#   scripts/sync_ftlc.sh [--version <tag>] [--target <a64-macos|a64-linux|x64-linux>]
#                        [--out <path>] [--print-version]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
VERSION_H="${REPO_ROOT}/src/version.h"

VERSION=""
TARGET=""
OUT_PATH="${PREFIX:-${HOME}/.ftlc}/bin/ftlc"
PRINT_ONLY=0

while [ $# -gt 0 ]; do
  case "$1" in
    --version)       VERSION="$2"; shift 2 ;;
    --target)        TARGET="$2"; shift 2 ;;
    --out)           OUT_PATH="$2"; shift 2 ;;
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

echo "Downloading official FTLC ${VERSION} (${BIN_NAME}) -> ${OUT_PATH}"
curl -fsSL --retry 3 --retry-delay 2 "${BASE_URL}/checksums.txt" -o "${TMPD}/checksums.txt"
curl -fsSL --retry 3 --retry-delay 2 "${BASE_URL}/${BIN_NAME}" -o "${TMPD}/${BIN_NAME}"

EXP="$(awk -v name="${BIN_NAME}" '{sub(/^[*]/, "", $2); sub(/^\.\//, "", $2); if ($2 == name) print $1}' "${TMPD}/checksums.txt")"
if ! [[ "${EXP}" =~ ^[0-9a-fA-F]{64}$ ]]; then
  echo "ERROR: missing or invalid SHA-256 entry for ${BIN_NAME} in checksums.txt" >&2
  exit 1
fi

if command -v sha256sum >/dev/null 2>&1; then
  GOT="$(sha256sum "${TMPD}/${BIN_NAME}" | awk '{print $1}')"
else
  GOT="$(shasum -a 256 "${TMPD}/${BIN_NAME}" | awk '{print $1}')"
fi

if [ "${EXP}" != "${GOT}" ]; then
  echo "ERROR: SHA-256 mismatch for ${BIN_NAME}: expected=${EXP} got=${GOT}" >&2
  exit 1
fi

mkdir -p "$(dirname "${OUT_PATH}")"
install -m 755 "${TMPD}/${BIN_NAME}" "${OUT_PATH}"
echo "Verified ${BIN_NAME} (${EXP}) -> ${OUT_PATH}"
