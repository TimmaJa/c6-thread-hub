#!/usr/bin/env bash
# One-time toolchain setup on macOS (Apple Silicon or Intel). Needs Homebrew and Xcode
# command line tools. Installs the pinned SDKs under ~/c6-local-hub (about 9 GB) and builds once.
# Takes 30-60 minutes, mostly downloads. Safe to re-run.
set -eo pipefail
project=$(cd "$(dirname "$0")/.." && pwd)
R=${C6_HUB_BUILD_ROOT:-$HOME/c6-local-hub}
mkdir -p "$R"
brew install cmake ninja dfu-util ccache pkg-config openssl@3
if [[ ! -d "$R/esp-idf/.git" ]]; then
    git clone --branch v5.5.5 --depth 1 --recursive --shallow-submodules https://github.com/espressif/esp-idf.git "$R/esp-idf"
fi
[[ $(git -C "$R/esp-idf" describe --tags --exact-match) == v5.5.5 ]]
(cd "$R/esp-idf" && ./install.sh esp32c6)
source "$R/esp-idf/export.sh"
if [[ ! -d "$R/esp-matter/.git" ]]; then
    git clone --branch release/v1.5 https://github.com/espressif/esp-matter.git "$R/esp-matter"
fi
cd "$R/esp-matter"
git checkout ae9001236dddd3f5fd953bed1c4f483c1b9beba3
git submodule update --init --depth 1
(cd connectedhomeip/connectedhomeip &&
    [[ $(git rev-parse HEAD) == 392b307067a10514615ea4fbd3edae5da5b25133 ]] &&
    python3 scripts/checkout_submodules.py --platform esp32 linux --shallow)
./install.sh --no-host-tool
echo "Toolchain ready. Now building once:"
"$project/scripts/build-mac.sh"
