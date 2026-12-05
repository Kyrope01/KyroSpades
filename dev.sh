#!/bin/sh
# The dev loop in one command, from the MSYS2 UCRT64 shell:
#   sh dev.sh          pull, turret models, smoke tests, build
#   sh dev.sh run      the same, then launch the client
#   sh dev.sh test     pull, turret models, the whole test suite, build
set -e
cd "$(dirname "$0")"
mode="${1:-build}"

echo "==> pull"
git pull --ff-only --autostash

# The turret models are binary, and binary cannot ride the tool that pushes
# the code: copy them once from the local XRSpades checkout and let git
# carry them from there. Missing models leave the turrets invisible, never
# the game down.
echo "==> turret models"
models_dir="resources/kv6/turrets"
if [ ! -f "$models_dir/TurretBaseMG.kv6" ] || git status --porcelain -- "$models_dir" 2>/dev/null | grep -q .; then
        src=$(find /c/Ace_of_Spades "$HOME" -name TurretBaseMG.kv6 -print 2>/dev/null | head -n 1)
        if [ -n "$src" ]; then
                mkdir -p "$models_dir"
                for f in TurretBaseMG.kv6 TurretHeadMG1.kv6 TurretHeadMG2.kv6 TurretHeadMG3.kv6 TurretMG3Barrels.kv6 Casing.kv6; do
                        cp "$(dirname "$src")/$f" "$models_dir/$f"
                done
                if git add "$models_dir" && git commit -m "Add the turret models from the XRSpades checkout" && git push; then
                        echo "models copied from $src and pushed"
                else
                        echo "!! models copied from $src but not pushed; commit them by hand" >&2
                fi
        else
                echo "!! TurretBaseMG.kv6 not found under /c/Ace_of_Spades or $HOME" >&2
                echo "!! the turrets stay invisible until the models land in $models_dir" >&2
        fi
fi

if [ "$mode" = "test" ]; then
        echo "==> full test suite"
        failed=""
        for t in tests/*_test.py; do
                echo "-- $t"
                if python3 "$t"; then :; else echo "!! FAILED: $t"; failed="$failed $t"; fi
        done
        if [ -n "$failed" ]; then
                echo "!! failures:$failed"
        fi
else
        echo "==> smoke extension tests"
        python3 tests/smoke_ext_test.py
fi

if [ ! -f build/CMakeCache.txt ]; then
        echo "no build/ configuration: configure with cmake once first (see README)" >&2
        exit 1
fi
echo "==> build"
cmake --build build -j

cfg="build/KyroSpades/config.ini"
if [ -f "$cfg" ] && ! grep -q "^smoke_extension *= *1" "$cfg"; then
        echo "==> note: smoke_extension is not 1 in build/KyroSpades/config.ini, the smoke extension stays off"
fi

if [ "$mode" = "run" ]; then
        echo "==> launch"
        cd build/KyroSpades
        exec ./client.exe
fi
echo "==> done"
