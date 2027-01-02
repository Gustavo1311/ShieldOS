#!/bin/bash
# The login pages the Email app opens (packages/app-mail: OAuth.java and Account.java), seen by Véu's own code
# through page_shot at the width of a phone (412): each one should end with its login fields ("campos" > 0) and no
# text drawn over another ("textos sobrepostos": 0, a label under a field). Informational, it needs the network:
#   cmake --build build/host --target page_shot && tools/login_sites.sh [build/host] [seconds]
# Apple's form is in a frame of idmsa.apple.com: it takes some tens of seconds here.
cd "$(dirname "$0")/.." || exit 1
BUILD=${1:-build/host}
SECS=${2:-40}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
GOOGLE_ID=$(grep '^google.id=' packages/app-mail/root/usr/share/app-mail/oauth.conf | cut -d= -f2)
MS_ID=$(grep '^microsoft.id=' packages/app-mail/root/usr/share/app-mail/oauth.conf | cut -d= -f2)
CHALLENGE=E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM  # any S256 challenge: the page only has to open
SITES=(
  "Gmail|https://accounts.google.com/o/oauth2/v2/auth?client_id=$GOOGLE_ID&response_type=code&redirect_uri=http%3A%2F%2F127.0.0.1%3A8765&scope=https%3A%2F%2Fmail.google.com%2F%20openid%20email&code_challenge=$CHALLENGE&code_challenge_method=S256&state=t&access_type=offline&prompt=consent"
  "Outlook|https://login.microsoftonline.com/common/oauth2/v2.0/authorize?client_id=$MS_ID&response_type=code&redirect_uri=https%3A%2F%2Flogin.microsoftonline.com%2Fcommon%2Foauth2%2Fnativeclient&scope=https%3A%2F%2Foutlook.office.com%2FIMAP.AccessAsUser.All%20offline_access&code_challenge=$CHALLENGE&code_challenge_method=S256&state=t&prompt=select_account"
  "Yahoo|https://login.yahoo.com/myaccount/security/app-password/"
  "iCloud|https://account.apple.com/sign-in"
)
status=0
for s in "${SITES[@]}"; do
  name=${s%%|*}
  url=${s#*|}
  report=$(SECONDS_RUN=$SECS timeout $((SECS + 300)) "$BUILD/page_shot" "$url" "$OUT/$name.png" 412 2>/dev/null)
  fields=$(echo "$report" | sed -n 's/^desenho: .*imagem), \([0-9]*\) campos/\1/p')
  over=$(echo "$report" | sed -n 's/^textos sobrepostos: \([0-9]*\)/\1/p')
  echo "$name: ${fields:-0} campos, ${over:-?} textos sobrepostos  ($(echo "$report" | grep -m1 '^Página' | cut -c1-100))"
  [ "${fields:-0}" -gt 0 ] && [ "${over:-1}" -eq 0 ] || status=1
done
exit $status
