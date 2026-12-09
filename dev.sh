#!/bin/sh
# The dev loop in one command, from the MSYS2 UCRT64 shell:
#   sh dev.sh          pull, smoke tests, build
#   sh dev.sh run      the same, then launch the client
#   sh dev.sh test     pull, the whole test suite, build
set -e
cd "$(dirname "$0")"
mode="${1:-build}"

echo "==> pull"
self_before=$(md5sum dev.sh | cut -d' ' -f1)
git pull --ff-only --autostash
# A pull can rewrite this very script while the shell still reads the old
# copy from its open file: every line below the pull would then be the old
# ones, silently skipping new steps. Start over when that happens.
if [ "$(md5sum dev.sh | cut -d' ' -f1)" != "$self_before" ]; then
        echo "==> dev.sh changed upstream, restarting it"
        exec sh dev.sh "$@"
fi

# The mode's assets used to sit scattered through the stock folders;
# drop the old copies so no stale file outranks the new tree.
rm -rf "resources/kv6/turrets" "resources/kv6/player_custom" "resources/store" \
       "resources/kv6/TowerDefense" "resources/TowerDefense/Models" \
       "build/KyroSpades/kv6/turrets" "build/KyroSpades/kv6/player_custom" \
       "build/KyroSpades/kv6/TowerDefense" "build/KyroSpades/store" \
       "build/KyroSpades/TowerDefense/Models"

# The mode's whole asset tree rides the repo: the turret models, the
# outfit models, the weapon mods and the sounds all stand in
# resources/TowerDefense, kept there directly - nothing is copied in
# from a checkout any more. The store's texts are the one word still
# borrowed from the local XRSpades checkout; STORE_ASSETS overrides
# the default path.
echo "==> store texts"
store_src="${STORE_ASSETS:-/c/Ace_of_Spades/ZEROSPADES/Seriuspadesx/Resources/TowerDefense/Store}"
store_dir="resources/TowerDefense/store"
if [ -f "$store_src/intro.txt" ]; then
        mkdir -p "$store_dir"
        for f in intro.txt items.txt; do
                if [ -f "$store_src/$f" ]; then
                        cp -f "$store_src/$f" "$store_dir/$f"
                fi
        done
        echo "store texts copied from $store_src"
else
        echo "!! no store texts under $store_src" >&2
        echo "!! set STORE_ASSETS or the mode intro stays hidden" >&2
fi

# The mode's own sounds: every wav the mode ships lives in the one
# common folder, boss samples and turret voices alike; the stock
# shells stay put. Strays at the checkout root or beside the exe are
# moved in too - CMake copies the whole resources tree next to the
# exe, so a stray there lands in the player's install root.
echo "==> mode sounds"
sounds_dir="resources/TowerDefense/wav"
mkdir -p "$sounds_dir"
moved=0
for f in resources/FireTurretMG*.wav resources/SpinTick.wav \
         build/KyroSpades/FireTurretMG*.wav build/KyroSpades/SpinTick.wav \
         resources/wav/FireTurretMG*.wav resources/wav/SpinTick.wav \
         build/KyroSpades/wav/FireTurretMG*.wav build/KyroSpades/wav/SpinTick.wav \
         resources/TowerDefense/Sounds/*.wav \
         resources/TowerDefense/wav/Turrets/*.wav; do
        [ -f "$f" ] || continue
        mv -f "$f" "$sounds_dir/"
        moved=1
done
if [ "$moved" = 1 ]; then
        echo "mode sounds moved into TowerDefense/wav"
fi
rm -rf resources/TowerDefense/wav/Turrets build/KyroSpades/TowerDefense/wav/Turrets
rm -rf resources/TowerDefense/Sounds build/KyroSpades/TowerDefense/Sounds

# The build's post-build copy only runs on a relink, so an asset-only
# change would sit in resources/ unseen by the game. Mirror the mode's
# whole folder into the live build folder when one exists.
if [ -d "build/KyroSpades" ] && [ -d "resources/TowerDefense" ]; then
        cp -rf "resources/TowerDefense" "build/KyroSpades/"
fi

# The banner's book and its pictures live in the repo's Banner folder; the
# post-build copy only runs on a relink, so mirror the whole folder here too,
# the same way, keeping the strip's pictures fresh without a rebuild.
if [ -d resources/Banner ] && [ -d build/KyroSpades ]; then
        mkdir -p build/KyroSpades/Banner
        cp -f resources/Banner/* build/KyroSpades/Banner/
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
