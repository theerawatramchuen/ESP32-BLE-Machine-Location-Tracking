#!/bin/sh
# Private CA + certificates for mutual-TLS MQTT (EC P-256: fast handshakes on ESP32).
#   ./gen_certs.sh init <broker-dns-name> [extra-dns ...]   CA, broker server cert, rtls-backend client cert
#   ./gen_certs.sh gateway <gw-id>                          per-gateway client cert (CN = gateway ID)
# Output: ../certs/   Keep ca.key offline / in a vault.
set -eu
DIR="$(cd "$(dirname "$0")/.." && pwd)/certs"
DAYS_CA=3650
DAYS_LEAF=1825
mkdir -p "$DIR"
cd "$DIR"

newkey() { openssl ecparam -name prime256v1 -genkey -noout -out "$1"; chmod 600 "$1"; }

case "${1:-}" in
init)
    [ $# -ge 2 ] || { echo "usage: $0 init <broker-dns> [dns...]"; exit 1; }
    shift
    if [ ! -f ca.key ]; then
        newkey ca.key
        openssl req -x509 -new -key ca.key -sha256 -days $DAYS_CA -subj "/O=RTLS/CN=RTLS Root CA" -out ca.crt
    fi
    SAN="DNS:localhost,DNS:mqtt"
    for d in "$@"; do SAN="$SAN,DNS:$d"; done
    newkey server.key
    openssl req -new -key server.key -subj "/O=RTLS/CN=$1" -out server.csr
    printf "subjectAltName=%s\nextendedKeyUsage=serverAuth\n" "$SAN" > server.ext
    openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days $DAYS_LEAF -sha256 \
        -extfile server.ext -out server.crt
    newkey rtls-backend.key
    openssl req -new -key rtls-backend.key -subj "/O=RTLS/CN=rtls-backend" -out rtls-backend.csr
    printf "extendedKeyUsage=clientAuth\n" > client.ext
    openssl x509 -req -in rtls-backend.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days $DAYS_LEAF -sha256 \
        -extfile client.ext -out rtls-backend.crt
    # mosquitto runs as uid 1883 in the official image; backend containers as uid 10001
    chmod 644 server.key rtls-backend.key
    rm -f ./*.csr ./*.ext
    echo "CA, broker (server.crt) and backend (rtls-backend.crt) certificates written to $DIR"
    ;;
gateway)
    [ $# -eq 2 ] || { echo "usage: $0 gateway <gw-id>"; exit 1; }
    GW="$2"
    case "$GW" in *[!A-Za-z0-9_.:-]*) echo "invalid gateway id"; exit 1;; esac
    newkey "$GW.key"
    openssl req -new -key "$GW.key" -subj "/O=RTLS/CN=$GW" -out "$GW.csr"
    printf "extendedKeyUsage=clientAuth\n" > client.ext
    openssl x509 -req -in "$GW.csr" -CA ca.crt -CAkey ca.key -CAcreateserial -days $DAYS_LEAF -sha256 \
        -extfile client.ext -out "$GW.crt"
    rm -f "$GW.csr" client.ext
    echo "gateway certificate: $DIR/$GW.crt / $GW.key"
    ;;
*)
    echo "usage: $0 init <broker-dns> [dns...] | gateway <gw-id>"; exit 1;;
esac
