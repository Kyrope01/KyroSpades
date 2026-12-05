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

# Binary assets - the turret models, and later the sounds - do not ride
# the tool that pushes the code. Copy them by hand from the local XRSpades
# checkout, git push them once; this script only warns when they are gone.
echo "==> turret models"
if [ ! -f "resources/kv6/turrets/TurretBaseMG.kv6" ]; then
        echo "!! resources/kv6/turrets lacks its models; copy them from the XRSpades checkout and push" >&2
        echo "!! the turrets stay invisible until then" >&2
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
