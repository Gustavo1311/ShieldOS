#!/usr/bin/env bash
# Creates the fixed keys (APK and .spi packages) and stores them in the Secrets of the GitHub repository.
# It can run again: existing keys do not change. Keep a copy of ~/.shieldapp-signing: without it there is no way
# to publish updates that install over the versions already distributed.
set -euo pipefail
umask 077
cd "$(dirname "${BASH_SOURCE[0]}")/.."
D="$HOME/.shieldapp-signing"
mkdir -p "$D"
if [ ! -f "$D/shield.p12" ]; then
  openssl rand -hex 24 > "$D/pass.txt"
  openssl req -x509 -newkey rsa:4096 -sha256 -days 10950 -nodes -subj "/CN=Shield App" \
    -keyout "$D/key.pem" -out "$D/cert.pem" 2>/dev/null
  openssl pkcs12 -export -name shield -inkey "$D/key.pem" -in "$D/cert.pem" -out "$D/shield.p12" -passout "file:$D/pass.txt"
  rm "$D/key.pem"
fi
base64 -w0 "$D/shield.p12" | gh secret set SHIELD_KEYSTORE_B64
tr -d '\n' < "$D/pass.txt" | gh secret set SHIELD_KEYSTORE_PASS

# Ed25519 key of the packages: only it signs apps with a window
if [ ! -f "$D/spi.key" ]; then
  openssl genpkey -algorithm ed25519 -outform DER -out "$D/ed.der"
  hex() { tail -c 32 | od -An -v -tx1 | tr -d ' \n'; }
  printf 'SHIELD-SPI-SECRET-KEY-V1\n%s%s\n' "$(hex < "$D/ed.der")" \
    "$(openssl pkey -inform DER -in "$D/ed.der" -pubout -outform DER | hex)" > "$D/spi.key"
  rm "$D/ed.der"
fi
gh secret set SHIELD_SPI_KEY < "$D/spi.key"
gh secret list
