#!/bin/sh
# Linux: права на захват кольца HSR без запуска unimon от root.
#
# unimon принимает HSR через libpcap (сырой сокет AF_PACKET) и включает
# на карте promiscuous-режим — нужны возможности cap_net_raw и
# cap_net_admin (как у dumpcap из Wireshark). Они выдаются файлу программы
# и ТЕРЯЮТСЯ при каждой пересборке — после сборки запустите скрипт снова.
#
#   scripts/setcap.sh                     # build/bin/unimon (+ unimon_mcp, capture_bench)
#   scripts/setcap.sh путь/к/unimon ...   # свои файлы
#
# Нужен sudo (спросит пароль) и пакет libcap2-bin (setcap).
set -e
cd "$(dirname "$0")/.."

if [ "$#" -eq 0 ]; then
    set -- build/bin/unimon
    for extra in build/bin/unimon_mcp build/bin/capture_bench; do
        [ -f "$extra" ] && set -- "$@" "$extra"
    done
fi

SETCAP="$(command -v setcap || echo /usr/sbin/setcap)"
for bin in "$@"; do
    if [ ! -f "$bin" ]; then
        echo "нет файла: $bin (сначала соберите unimon)" >&2
        exit 1
    fi
    sudo "$SETCAP" cap_net_raw,cap_net_admin+eip "$bin"
    getcap "$bin" 2>/dev/null || /usr/sbin/getcap "$bin"
done
