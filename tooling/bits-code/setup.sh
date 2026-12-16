#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/../.."

export DEBIAN_FRONTEND=noninteractive

echo "Installing development packages..."
apt-get update
apt-get install --yes --no-install-recommends \
  ca-certificates \
  clang-format-14 \
  libc++-dev \
  libc++abi-dev \
  libjson-xs-perl \
  lcov \
  shellcheck

echo "Checking CMake version..."
bin/install-cmake

echo "Installing Bazelisk..."
arch="$(uname -m)"
case "$arch" in
  x86_64) bazelisk_arch=amd64 ;;
  aarch64|arm64) bazelisk_arch=arm64 ;;
  *)
    echo "Unsupported architecture for Bazelisk: $arch" >&2
    exit 1
    ;;
esac
curl -fsSL \
  "https://github.com/bazelbuild/bazelisk/releases/download/v1.15.0/bazelisk-linux-${bazelisk_arch}" \
  -o /usr/local/bin/bazelisk
chmod 0755 /usr/local/bin/bazelisk

echo "Prefetching CMake dependencies..."
cmake -S . -B .build/setup -DDD_TRACE_BUILD_TESTING=1

echo "Prefetching Bazel dependencies..."
bazelisk --bazelrc=.bazelrc.std fetch dd_trace_cpp
bazelisk --bazelrc=.bazelrc.absl fetch dd_trace_cpp

echo "Repository setup complete."
