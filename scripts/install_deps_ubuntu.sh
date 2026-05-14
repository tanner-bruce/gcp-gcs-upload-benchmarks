#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
sudo apt-get update
sudo apt-get install -y \
  build-essential \
  ca-certificates \
  cmake \
  curl \
  git \
  ninja-build \
  pkg-config \
  tar \
  unzip \
  zip

if [[ ! -d "${HOME}/vcpkg" ]]; then
  git clone https://github.com/microsoft/vcpkg.git "${HOME}/vcpkg"
  "${HOME}/vcpkg/bootstrap-vcpkg.sh"
fi

(
  cd "${repo_root}"
  "${HOME}/vcpkg/vcpkg" install
)

echo "Configure with:"
echo "cmake --preset vcpkg-release"
echo "cmake --build --preset vcpkg-release"
