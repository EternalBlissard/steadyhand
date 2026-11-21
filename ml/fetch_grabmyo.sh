#!/usr/bin/env bash
# Download GRABMyo v1.1.0 (about 10 GB) from PhysioNet into data/raw/grabmyo.
# The dataset is open access under CC BY 4.0. See NOTICE for attribution.
#
# Usage: ml/fetch_grabmyo.sh [destination]
set -euo pipefail

dest="${1:-data/raw/grabmyo}"
url="https://physionet.org/files/grabmyo/1.1.0/"

mkdir -p "$dest"
# -N skips files that are already complete; -c resumes partial ones.
wget -r -N -c -np -nH --cut-dirs=3 -R "index.html*" -P "$dest" "$url"

echo "Downloaded to $dest. Verify with: (cd $dest && sha256sum -c SHA256SUMS.txt)"
