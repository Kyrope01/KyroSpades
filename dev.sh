#!/bin/sh
# The dev loop in one command, from the MSYS2 UCRT64 shell:
#   sh dev.sh          pull, turret models, smoke tests, build
#   sh dev.sh run      the same, then launch the client
#   sh dev.sh test     pull, turret models, the whole test suite, build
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

# Binary assets never ride git: the tool that pushes the code mangles
# bytes, and pushing by hand asks for credentials that pull does not.
# The turret models come straight from the local XRSpades checkout
# every run, into the git-ignored resources folder. TURRET_ASSETS
# overrides the default checkout path.
echo "==> turret models"
models_src="${TURRET_ASSETS:-/c/Ace_of_Spades/ZEROSPADES/Seriuspadesx/Resources/TowerDefense/Models/Turrets}"
models_dir="resources/TowerDefense/Models/Turrets"
if [ -f "$models_src/TurretBaseMG.kv6" ]; then
        mkdir -p "$models_dir"
        for f in TurretBaseMG.kv6 TurretHeadMG1.kv6 TurretHeadMG2.kv6 TurretHeadMG3.kv6 TurretMG3Barrels.kv6 Casing.kv6; do
                cp -f "$models_src/$f" "$models_dir/$f"
        done
        echo "models copied from $models_src"
else
        echo "!! no turret models under $models_src" >&2
        echo "!! set TURRET_ASSETS or the turrets stay invisible" >&2
fi

# The outfit skins ride the same rule: copied from the local XRSpades
# checkout every run, never git. SKIN_ASSETS overrides the default path.
echo "==> player outfit models"
skins_src="${SKIN_ASSETS:-/c/Ace_of_Spades/ZEROSPADES/Seriuspadesx/Resources/Models/Player/Custom}"
skins_dir="resources/TowerDefense/Models/Player"
if [ -f "$skins_src/ZombieGrunt1/Head.kv6" ]; then
        for d in ZombieGrunt1 ZombieGrunt2 ZombieGrunt3 ZombieSpitter ZombieLeaper ZombiePurple ZombieYellow ZombieTank ZombieBoomer; do
                mkdir -p "$skins_dir/$d"
                for f in Dead.kv6 Head.kv6 Torso.kv6 TorsoCrouch.kv6 Arms.kv6 Leg.kv6 LegCrouch.kv6 LegRight.kv6 LegRightCrouch.kv6; do
                        if [ -f "$skins_src/$d/$f" ]; then
                                cp -f "$skins_src/$d/$f" "$skins_dir/$d/$f"
                        fi
                done
        done
        echo "outfit models copied from $skins_src"
else
        echo "!! no outfit models under $skins_src" >&2
        echo "!! set SKIN_ASSETS or the outfits stay hidden" >&2
fi

# The mode's assets used to sit scattered through the stock folders;
# drop the old copies so no stale file outranks the new tree.
rm -rf "resources/kv6/turrets" "resources/kv6/player_custom" "resources/store" \
       "build/KyroSpades/kv6/turrets" "build/KyroSpades/kv6/player_custom" \
       "build/KyroSpades/store"

# The store's own words ride the same rule: the mode's intro and the
# shelf's card texts come from the local XRSpades checkout, never git.
# STORE_ASSETS overrides the default path.
echo "==> store texts"
store_src="${STORE_ASSETS:-/c/Ace_of_Spades/ZEROSPADES/Seriuspadesx/Resources/TowerDefense/Store}"
store_dir="resources/TowerDefense/Store"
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
        echo "!! set STORE_ASSETS or the mode intro stays hidden" fi

# The shelf's dresses: the weapon models the cards stand for, copied
# from the local XRspades checkout every run, never git. MODS_ASSETS
# overrides the default path.
echo "==> weapon mods"
mods_src="${MODS_ASSETS:-/c/Ace_of_Spades/ZEROSPADES/Seriuspadesx/Resources/TowerDefense/WeaponMods}"
mods_dir="resources/TowerDefense/WeaponMods"
if [ -f "$mods_src/RifleLvl1/Models/Weapons/Rifle/Weapon.kv6" ]; then
        mkdir -p "$mods_dir"
        cp -rf "$mods_src/." "$mods_dir/"
        echo "weapon mods copied from $mods_src"
else
        echo "!! no weapon mods under $mods_src, the cards stand without them" >&2
fi

# The mode's own sounds, copied for the day the client speaks opus.
# Kyro's ears take wav only, so these stand as reference.
echo "==> mode sounds"
sounds_src="${SOUNDS_ASSETS:-/c/Ace_of_Spades/ZEROSPADES/Seriuspadesx/Resources/TowerDefense/Sounds}"
sounds_dir="resources/TowerDefense/Sounds"
if [ -d "$sounds_src/Turrets" ]; then
        mkdir -p "$sounds_dir"
        cp -rf "$sounds_src/." "$sounds_dir/"
        echo "mode sounds copied from $sounds_src"
else
        echo "!! no mode sounds under $sounds_src" >&2
fi

# The build's post-build copy only runs on a relink, so an asset-only
# change would sit in resources/ unseen by the game. Mirror the mode's
# whole folder into the live build folder when one exists.
if [ -d "build/KyroSpades" ] && [ -d "resources/TowerDefense" ]; then
        cp -rf "resources/TowerDefense" "build/KyroSpades/"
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
