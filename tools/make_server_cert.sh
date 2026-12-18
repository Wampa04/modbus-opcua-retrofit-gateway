#!/usr/bin/env bash
# Creates the files for securing the OPC UA server (run on the Pi):
#   own/server_cert.der   self-signed server certificate (RSA 2048, SHA-256, 5 years)
#   own/server_key.der    its private key, readable by the owner only
#   trusted/              folder for the certificates of trusted clients (initially empty)
#   users.toml            user "reader" with a random password, readable by the owner only
#
# Usage: tools/make_server_cert.sh [target folder]      default: ~/gateway-pki
#
# The certificate contains the server's ApplicationUri (must match kApplicationUri in
# opcua_server.cpp), the host name and all IP addresses of the Pi. Existing files are not
# overwritten; delete own/ first to get a new certificate.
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
# Users of the OPC UA server, all read-only. Readable by the owner only (chmod 600).
[[user]]
name = "reader"
password = "$password"
EOF
    echo "wrote $users"
    echo "      user: reader  password: $password"
fi

echo "client certificates go into $dir/trusted (one file per client, DER or PEM)"
