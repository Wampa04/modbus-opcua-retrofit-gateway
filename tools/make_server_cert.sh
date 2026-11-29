#!/usr/bin/env bash
# Legt die Dateien für die Absicherung des OPC-UA-Servers an (auf dem Pi ausführen):
#   own/server_cert.der   selbst signiertes Serverzertifikat (RSA 2048, SHA-256, 5 Jahre)
#   own/server_key.der    privater Schlüssel dazu, nur für den Besitzer lesbar
#   trusted/              Ordner für die Zertifikate zugelassener Clients (anfangs leer)
#   users.toml            Benutzer "reader" mit zufälligem Passwort, nur für den Besitzer lesbar
#
# Aufruf: tools/make_server_cert.sh [Zielordner]      Standard: ~/gateway-pki
#
# Das Zertifikat enthält die ApplicationUri des Servers (muss zu kApplicationUri in
# opcua_server.cpp passen), den Hostnamen und alle IP-Adressen des Pi. Vorhandene Dateien
# werden nicht überschrieben; für ein neues Zertifikat own/ vorher löschen.
set -euo pipefail

dir="${1:-$HOME/gateway-pki}"
application_uri="urn:ba-retrofit-gateway:server"

umask 077
mkdir -p "$dir/own" "$dir/trusted"

cert="$dir/own/server_cert.der"
key="$dir/own/server_key.der"
if [[ -e "$cert" || -e "$key" ]]; then
    echo "certificate or key already exists in $dir/own, nothing changed" >&2
else
    san="URI:$application_uri,DNS:$(hostname),DNS:localhost"
    for ip in $(hostname -I); do
        san="$san,IP:$ip"
    done

    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 1825 \
        -subj "/CN=Retrofit-Gateway/O=BA Retrofit-Gateway" \
        -addext "subjectAltName=$san" \
        -addext "basicConstraints=critical,CA:FALSE" \
        -addext "keyUsage=critical,digitalSignature,nonRepudiation,keyEncipherment,dataEncipherment" \
        -addext "extendedKeyUsage=serverAuth,clientAuth" \
        -keyout "$tmp/key.pem" -out "$tmp/cert.pem" 2>/dev/null
    openssl x509 -in "$tmp/cert.pem" -outform DER -out "$cert"
    openssl pkey -in "$tmp/key.pem" -outform DER -out "$key"
    chmod 644 "$cert"
    echo "wrote $cert"
    echo "      subjectAltName: $san"
    echo "wrote $key"
fi

users="$dir/users.toml"
if [[ -e "$users" ]]; then
    echo "$users already exists, nothing changed" >&2
else
    password="$(openssl rand -base64 18)"
    cat > "$users" <<EOF
# Benutzer des OPC-UA-Servers, alle nur mit Leserecht. Nur für den Besitzer lesbar (chmod 600).
[[user]]
name = "reader"
password = "$password"
EOF
    echo "wrote $users"
    echo "      user: reader  password: $password"
fi

echo "client certificates go into $dir/trusted (one file per client, DER or PEM)"
