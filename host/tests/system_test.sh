#!/usr/bin/env bash
# Teste de sistema: gera o shieldos.zip, da boot no Shield OS (versao host) e
# executa um roteiro de comandos conferindo seguranca, pacotes, cofre e shell.
# Uso: system_test.sh <shieldos-host> <mkrootfs> <raiz_do_projeto> <dir_trabalho>
set -u
HOST="$1"; MKROOTFS="$2"; ROOT="$3"; WORK="$4"
rm -rf "$WORK"; mkdir -p "$WORK/keys"
mkdir -p "$WORK/dex"; echo codigo > "$WORK/dex/app-calculator.dex"
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/shieldos.zip" "$WORK/keys" "$WORK/dex" 7 2>/dev/null || { echo "mkrootfs falhou"; exit 1; }

run() { timeout 120 "$HOST" --zip "$WORK/shieldos.zip" --data "$WORK/data" < "$1" 2>&1 | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g'; }

cat > "$WORK/boot1.txt" <<'IN'
teste
segredo1
segredo1
teste
segredo1
exit
IN
cat > "$WORK/boot2.txt" <<'IN'
teste
segredo1
echo "R:whoami=$(whoami)"
cat /etc/shadow; echo "R:shadow=$?"
sudo cat /etc/shadow | grep -c pbkdf2-sha256
segredo1
cd /../../..; echo "R:jail=$(pwd)"
cat /var/lib/meta.db; echo "R:meta=$?"
sudo sh -c "echo x >> /var/log/audit.log"; echo "R:audit_write=$?"
echo "R:pkgs=$(spi list | wc -l)"
hello-shield | grep -q Ed25519 && echo "R:hello=ok"
motion | grep -q "permissao negada" && echo "R:cap_denied=ok"
location; echo "R:location=$?"
fetch https://example.com; echo "R:fw=$?"
vault init
cofre-teste-1
cofre-teste-1
vault unlock
cofre-teste-1
echo dado-secreto > ~/Vault/a.txt
vault lock
grep -c dado-secreto ~/.vault; echo "R:vault_plain=$?"
vault unlock
cofre-teste-1
echo "R:vault=$(cat ~/Vault/a.txt)"
vault lock
echo "R:arith=$((6*7))"
for i in 1 2 3; do echo -n "$i"; done; echo " R:for"
if [ -d /etc ]; then echo "R:if=ok"; fi
echo abc | tr 2>/dev/null; echo "R:notfound=$?"
mkdir -p p/root/usr/bin && echo "name=t-app" > p/manifest && echo "version=1.0" >> p/manifest
echo 'echo R:tapp=ok' > p/root/usr/bin/t-app && chmod 755 p/root/usr/bin/t-app
spi build p --unsigned > /dev/null
sudo spi install t-app-1.0.spi; echo "R:unsigned=$?"
spi keygen > /dev/null && spi build p > /dev/null && sudo spi trust ~/.spi/signing.pub > /dev/null
sudo spi install t-app-1.0.spi > /dev/null; t-app
spi verify --all --quiet; echo "R:verify=$?"
sudo spi remove hello-shield > /dev/null
exit
IN
cat > "$WORK/boot3.txt" <<'IN'
teste
segredo1
spi info hello-shield > /dev/null; echo "R:gone=$?"
echo "R:calc=$(spi info app-calculator | grep 1.0.9)"
exit
IN
run "$WORK/boot1.txt" > "$WORK/out1.txt"
run "$WORK/boot2.txt" > "$WORK/out2.txt"
# simula a atualizacao do sistema: chega uma versao nova de um aplicativo
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/novo.zip" "$WORK/keys" "$WORK/dex" 9 2>/dev/null
python3 -c "import sys,zipfile; open(sys.argv[2],'wb').write(zipfile.ZipFile(sys.argv[1]).read('var/cache/spi/app-calculator-1.0.9.spi'))" "$WORK/novo.zip" "$WORK/data/rootfs/var/cache/spi/app-calculator-1.0.9.spi"
run "$WORK/boot3.txt" > "$WORK/out3.txt"

fail=0
expect() {
  if grep -q -- "$2" "$WORK/$1"; then echo "ok     $3"; else echo "FALHOU $3 (esperado: $2)"; fail=1; fi
}
expect out1.txt "Conta 'teste' criada" "assistente de primeiro boot cria o usuario"
expect out1.txt "pre-instalado hello-shield" "pacotes base pre-instalados no boot"
expect out1.txt "\[ OK \] spid" "servicos do init"
expect out2.txt "R:whoami=teste" "login e shell"
expect out2.txt "R:shadow=1" "usuario comum nao le /etc/shadow"
expect out2.txt "^1$" "sudo le /etc/shadow com hash PBKDF2"
expect out2.txt "R:jail=/" "jaula de caminhos"
expect out2.txt "R:meta=1" "meta.db inacessivel"
expect out2.txt "R:audit_write=1" "log de auditoria imutavel ate para root"
expect out2.txt "R:pkgs= *4 *$" "spi list"
expect out2.txt "R:hello=ok" "programa de pacote .spi"
expect out2.txt "R:cap_denied=ok" "pacote sem permissao nao le sensores"
expect out2.txt "R:location=1" "localizacao desligada por privacidade"
expect out2.txt "R:fw=1" "firewall bloqueia por padrao"
expect out2.txt "R:vault_plain=1" "cofre nao guarda texto puro"
expect out2.txt "R:vault=dado-secreto" "cofre cifra e decifra"
expect out2.txt "R:arith=42" "aritmetica do shell"
expect out2.txt "123 R:for" "laco for"
expect out2.txt "R:if=ok" "if/then/fi"
expect out2.txt "R:notfound=127" "comando inexistente"
expect out2.txt "R:unsigned=1" "pacote nao assinado recusado"
expect out2.txt "R:tapp=ok" "pacote assinado e confiavel instalado"
expect out2.txt "R:verify=0" "integridade dos pacotes"
expect out2.txt "Shield OS desligado" "desligamento limpo"
expect out3.txt "R:gone=1" "pacote removido nao volta no boot seguinte"
expect out3.txt "R:calc=.*1.0.9" "pacote base e atualizado"
if [ $fail -ne 0 ]; then echo "--- saida ---"; tail -80 "$WORK/out2.txt"; fi
exit $fail
