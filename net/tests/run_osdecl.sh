#!/bin/bash
# 7.32: the platform the client declares to realmd, end to end on the PC (ASan+UBSan):
# "x86"/"Win" by default, "x86"/"OSX" with --osx; that is what makes a Windows-only Warden
# realm (vMaNGOS Warden.OSXEnabled = 0, SoloCraft) open no Warden session. fake_server.py
# plays realmd and reports what it saw.
#   run_osdecl.sh
set -e
N=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-/tmp/w3d_net_osdecl}
PORT=${PORT:-3981}
mkdir -p "$OUT"
SRC="$N/client.cpp $N/crypto.cpp $N/socket.cpp $N/inflate.cpp $N/movement.cpp $N/objects.cpp $N/transport.cpp \
$N/game.cpp $N/game_social.cpp $N/game_spells.cpp $N/game_items.cpp $N/game_life.cpp $N/result_text.cpp \
$N/factions.cpp $N/game_factions.cpp $N/game_vendor.cpp $N/game_quests.cpp $N/game_group.cpp $N/game_pet.cpp \
$N/game_friends.cpp $N/game_services.cpp $N/game_mail.cpp $N/game_auction.cpp $N/game_trade.cpp $N/game_water.cpp \
$N/tables.cpp"
g++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -I"$N" "$N/tools/w3dlogin.cpp" $SRC -o "$OUT/w3dlogin"

checks=0
fail() { echo "FAIL: $*"; exit 1; }

one() {   # one NAME "client arguments" EXPECTED_OS
    local name=$1 cargs=$2 want=$3 srv log="$OUT/server_$name.log" clog="$OUT/client_$name.log"
    # The listener is on PORT, the world on PORT + 1: macOS may have reserved that range
    # (a just-closed listener leaves 39xx refusing binds), so fall back to the 439xx
    # range, as run_warden.sh does.
    for p in "$PORT" $(seq 43900 43925); do
        python3 -u "$N/tests/fake_server.py" --port "$p" > "$log" 2>&1 &
        srv=$!
        for _ in $(seq 1 60); do
            grep -q "fake server:" "$log" && break
            kill -0 $srv 2>/dev/null || break
            sleep 0.1
        done
        grep -q "fake server:" "$log" && { PORT=$p; break; }
        kill $srv 2>/dev/null || true
        wait $srv 2>/dev/null || true
        srv=""
    done
    [ -n "$srv" ] || fail "$name: fake_server could not bind a port"
    echo PASSWORD | timeout 40 "$OUT/w3dlogin" "127.0.0.1:$PORT" test $cargs > "$clog" 2>&1 || true
    kill $srv 2>/dev/null || true
    wait $srv 2>/dev/null || true
    grep -q "arch x86 os $want" "$log" || { cat "$log"; fail "$name: the realm was not told x86/$want"; }
    checks=$((checks + 1))
    grep -q "character list" "$clog" || { cat "$clog"; fail "$name: the login did not reach the character list"; }
    checks=$((checks + 1))
    echo "ok   $name: realmd saw x86/$want, character list reached"
}

one default ""                      Win
one osx     "--osx --protocol 8"    OSX

echo "run_osdecl: $checks checks, 0 failed"
