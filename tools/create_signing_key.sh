#!/usr/bin/env bash
# Cria a chave fixa de assinatura do APK e a guarda nos Secrets do repositorio no GitHub.
# Rode UMA vez. Guarde uma copia de ~/.shieldapp-signing: sem ela nao ha como
# publicar atualizacoes que instalem por cima das versoes ja distribuidas.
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
gh secret list
