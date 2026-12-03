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
cd /../../..; echo "R:jail=$(pwd)"; cd ~
cat /var/lib/meta.db; echo "R:meta=$?"
sudo sh -c "echo x >> /var/log/audit.log"; echo "R:audit_write=$?"
echo "R:pkgs=$(spi list | wc -l)"
hello-shield | grep -q Ed25519 && echo "R:hello=ok"
motion 2>&1 | grep -q "permissao negada" && echo "R:cap_denied=ok"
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
H=/var/cache/spi/hello-shield-1.0.0.spi
sudo spi install --prefix /opt/hello $H > /dev/null; /opt/hello/bin/hello-shield | grep -q Ed25519 && echo "R:opt=ok"
sudo spi remove hello-shield > /dev/null; ls /opt | grep -q hello; echo "R:optgone=$?"
sudo spi install --prefix "/home/teste/Meus Programas/hello" $H > /dev/null
"/home/teste/Meus Programas/hello/bin/hello-shield" | grep -q Ed25519 && echo "R:homepkg=ok"
mv "Meus Programas" velho; mkdir -p "Meus Programas/hello/bin"; echo 'echo INVADIDO' > "Meus Programas/hello/bin/hello-shield"; chmod 755 "Meus Programas/hello/bin/hello-shield"
"/home/teste/Meus Programas/hello/bin/hello-shield"; echo "R:swap=$?"
sudo spi install --reinstall --prefix /etc/x $H; echo "R:badprefix=$?"
mkdir -p z/sub; echo "conteudo um" > z/a.txt; seq 1 5000 > z/sub/b.txt
zip z.zip z > /dev/null; extract z.zip > /dev/null; cat "z (1)/z/a.txt"
[ "$(sha256sum < z/sub/b.txt)" = "$(sha256sum < "z (1)/z/sub/b.txt")" ] && echo "R:zip=ok"
cp -r ext meu
sudo locale en; cat /nada; man fw | head -1; sudo locale pt; cat /nada
for f in t.tar.gz py.zip; do extract meu/$f > /dev/null; done; cat meu/t/d/oi.txt meu/py/d/oi.txt
for f in slip.zip slip.tar bomba.zip corta.zip mente.zip; do extract meu/$f; echo "R:$f=$?"; done
ls / | grep -q invadiu; echo "R:slip=$?"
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
python3 - "$WORK/data/rootfs/home/teste/ext" <<'PY'
# arquivos normais e maliciosos para o comando extract
import io, os, sys, tarfile, zipfile
d = sys.argv[1]; os.makedirs(d)
def z(name, items, **k):
    with zipfile.ZipFile(f"{d}/{name}", "w", zipfile.ZIP_DEFLATED) as f:
        for n, b in items: f.writestr(n, b)
def t(name, items, mode):
    with tarfile.open(f"{d}/{name}", mode) as f:
        for n, b in items:
            i = tarfile.TarInfo(n); i.size = len(b); f.addfile(i, io.BytesIO(b))
z("py.zip", [("d/oi.txt", b"oi-zip\n")]); t("t.tar.gz", [("./d/oi.txt", b"oi-tar\n")], "w:gz")
z("slip.zip", [("ok.txt", b"x"), ("../../../invadiu", b"x")]); t("slip.tar", [("../../../invadiu", b"x")], "w")
with zipfile.ZipFile(f"{d}/bomba.zip", "w", zipfile.ZIP_DEFLATED) as f:
    for i in range(6): f.writestr(f"{i}", b"\0" * (100 << 20))
good = open(f"{d}/py.zip", "rb").read(); open(f"{d}/corta.zip", "wb").write(good[:60])
z("mente.zip", [("g", b"A" * 100000)]); b = bytearray(open(f"{d}/mente.zip", "rb").read())
p = b.rfind(b"PK\x01\x02"); b[p + 24:p + 28] = (10).to_bytes(4, "little"); open(f"{d}/mente.zip", "wb").write(b)
PY
run "$WORK/boot2.txt" > "$WORK/out2.txt"
# simula a atualizacao do sistema: chega uma versao nova de um aplicativo
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/novo.zip" "$WORK/keys" "$WORK/dex" 9 2>/dev/null
python3 -c "import sys,zipfile; open(sys.argv[2],'wb').write(zipfile.ZipFile(sys.argv[1]).read('var/cache/spi/app-calculator-1.0.9.spi'))" "$WORK/novo.zip" "$WORK/data/rootfs/var/cache/spi/app-calculator-1.0.9.spi"
run "$WORK/boot3.txt" > "$WORK/out3.txt"

fail=0
expect() {
  # resultados comecam na coluna zero: sem isso o padrao casaria com o eco do comando
  local pat="$2"; case "$pat" in R:*) pat="^$pat";; esac
  if grep -q -- "$pat" "$WORK/$1"; then echo "ok     $3"; else echo "FALHOU $3 (esperado: $2)"; fail=1; fi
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
expect out2.txt "R:opt=ok" "pacote instalado em /opt funciona"
expect out2.txt "R:optgone=1" "remover limpa a pasta escolhida"
expect out2.txt "R:homepkg=ok" "pacote instalado na pasta pessoal funciona"
expect out2.txt "R:swap=12[67]" "programa trocado na pasta pessoal nao roda"
expect out2.txt "R:badprefix=1" "pasta do sistema recusada"
expect out2.txt "^conteudo um" "zip e extract"
expect out2.txt "R:zip=ok" "conteudo identico depois de compactar e extrair"
expect out2.txt "^oi-zip" "extrai zip de outro programa"
expect out2.txt "^oi-tar" "extrai tar.gz"
expect out2.txt "extract: slip.zip: recusado" "zip que sai da pasta e recusado"
expect out2.txt "extract: slip.tar: recusado" "tar que sai da pasta e recusado"
expect out2.txt "extract: bomba.zip: arquivo grande demais" "bomba de compactacao recusada"
expect out2.txt "extract: corta.zip: arquivo corrompido" "zip cortado recusado"
expect out2.txt "R:mente.zip=1" "zip com tamanho falso recusado"
expect out2.txt "R:slip=1" "nada gravado fora da pasta"
expect out2.txt "cat: /nada: no such file or directory" "comandos em ingles"
expect out2.txt "cat: /nada: arquivo ou diretorio inexistente" "comandos em portugues"
expect out2.txt "OUTGOING FIREWALL" "manual em ingles"
expect out3.txt "R:gone=1" "pacote removido nao volta no boot seguinte"
expect out3.txt "R:calc=.*1.0.9" "pacote base e atualizado"
if [ $fail -ne 0 ]; then echo "--- saida ---"; tail -80 "$WORK/out2.txt"; fi
exit $fail
