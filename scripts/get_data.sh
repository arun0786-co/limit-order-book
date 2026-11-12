#!/bin/sh
# Download the LOBSTER sample day (AMZN, 21 June 2012, ten levels) into data/.
# LOBSTER publishes these sample files for free; this copy is a public mirror on GitHub.
set -e
mkdir -p data
base="https://media.githubusercontent.com/media/kpetridis24/lobsim/master/sample_data"
for kind in message orderbook; do
    out="data/AMZN_2012-06-21_${kind}_10.csv"
    [ -s "$out" ] && [ "$1" != "--force" ] && continue
    curl -fsSL --retry 3 -o "$out" "$base/AMZN_2012-06-21_34200000_57600000_${kind}_10.csv"
done
wc -l data/*.csv
