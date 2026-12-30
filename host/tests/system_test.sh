#!/usr/bin/env bash
# System test: creates shieldos.zip, boots Shield OS (host version) and
# runs a script of commands checking security, packages, vault and shell.
# Usage: system_test.sh <shieldos-host> <mkrootfs> <project_root> <work_dir>
set -u
HOST="$1"; MKROOTFS="$2"; ROOT="$3"; WORK="$4"
rm -rf "$WORK"; mkdir -p "$WORK/keys"
mkdir -p "$WORK/dex"; echo codigo > "$WORK/dex/app-calculator.dex"; echo modulo > "$WORK/dex/shield-security.dex"
# Véu and Shield GL: libraries of their packages, built for this computer (programs/CMakeLists.txt)
case "$(uname -m)" in aarch64|arm64) ARCH=arm64 ;; arm*) ARCH=arm ;; *) ARCH=x64 ;; esac
mkdir -p "$WORK/dex/native/$ARCH"
for l in sxweb sxgl sxjava sxpython shieldkernel; do gzip -1nc "$(dirname "$HOST")/programs/$l.so" > "$WORK/dex/native/$ARCH/$l.so.gz"; done
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/shieldos.zip" "$WORK/keys" "$WORK/dex" 7 2>/dev/null || { echo "mkrootfs failed"; exit 1; }
mkdir -p "$WORK/data/private"; cut -c1-64 "$WORK/keys/shield-official.pub" > "$WORK/data/private/appkey"  # the key of the "APK"

run() { timeout 300 "$HOST" --zip "$WORK/shieldos.zip" --data "$WORK/data" < "$1" 2>&1 | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g'; }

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
su -c 'echo "R:su=$(whoami)"'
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
mkdir -p ~/Midia/Album; echo foto-um > ~/Midia/Album/f1.jpg; echo doc-secreto > ~/doc.txt
mkdir -p ~/.cache /data/System/teste/shield-ui /data/System/teste/system-update; echo registro > ~/.cache/x.log; echo interno > /data/System/teste/shield-ui/a.conf; echo interno > /data/System/teste/system-update/b.conf; mkdir -p /data/System/teste/app-gallery; echo "7000	x.mp4" > /data/System/teste/app-gallery/posicoes
backup scan teste > ~/sc.txt; echo "R:scanskip=$(grep -c shield-ui ~/sc.txt)$(grep -c system-update ~/sc.txt)$(grep -c app-gallery ~/sc.txt) $(grep -c "$(echo -e '^item\tarquivos')" ~/sc.txt)"
backup key > ~/k.txt; cat ~/k.txt | backup conferir; echo "R:keyform=$?"; echo abcdefghijkmnpqrstuv | backup conferir; echo "R:nosymbols=$?"; echo 'abcdefghijkmnpq!#*+=' | backup conferir; echo "R:nodigits=$?"
echo galeria > ~/sel.txt; echo arquivos >> ~/sel.txt
cat ~/k.txt ~/sel.txt | backup create teste ~/Backup/t.sbk | grep -c "^ok"
echo "R:sbkfile=$(ls ~/Backup)"
grep -c doc-secreto ~/Backup/t.sbk; echo "R:sbk_plain=$?"
echo "R:info=$(cat ~/k.txt | backup info ~/Backup/t.sbk | grep -c galeria)"
echo errada-errada | backup info ~/Backup/t.sbk; echo "R:wrongkey=$?"
head -n 1 ~/Backup/t.sbk > ~/cut.sbk; echo mudado > ~/doc.txt; cat ~/k.txt ~/sel.txt | backup restore ~/cut.sbk teste; echo "R:cut=$? $(cat ~/doc.txt)"
rm ~/doc.txt ~/Midia/Album/f1.jpg ~/.cache/x.log
cat ~/k.txt ~/sel.txt | backup restore ~/Backup/t.sbk teste > ~/r.txt; grep -c "^ok" ~/r.txt
echo "R:restored=$(cat ~/doc.txt) $(cat ~/Midia/Album/f1.jpg)"
echo "R:cache=$(ls ~/.cache | grep -c x.log) R:progname=$(grep "^progresso" ~/r.txt | grep -c "$(echo -e '\tarquivos\t')") R:checking=$(grep -c "^conferindo" ~/r.txt)"
K=/data/System/teste/app-backup/chaves.tsv
echo "R:nokeys=$(ls $K 2>/dev/null | grep -c chaves)"
echo | backup info ~/Backup/t.sbk > ~/n.txt; echo "R:emptykey=$? $(grep -c galeria ~/n.txt)"
mkdir -p /data/System/teste/app-backup; echo velho > $K; cat ~/k.txt | backup info ~/Backup/t.sbk > /dev/null; echo "R:oldkeys=$(ls $K 2>/dev/null | grep -c chaves)"
echo -e 'sistema\tprivacy.conf' > ~/sys.txt; cat ~/k.txt ~/sys.txt | backup restore ~/Backup/t.sbk teste; echo "R:sysrestore=$?"
sudo useradd outra
outra-senha1
outra-senha1
A=/data/System/teste/app-backup; mkdir -p $A; echo -e 'tema=claro\ncor=2' > $A/aparencia.conf
echo -e 'sistema\tconta\nsistema\tcontas\nsistema\taparencia.conf' > ~/sysp.txt
sudo sh -c 'cat /home/teste/k.txt /home/teste/sysp.txt | backup create teste /home/teste/Backup/s.sbk' | grep -c "^ok"
H1=$(sudo grep "^outra:" /etc/shadow); sudo userdel outra > /dev/null; echo escuro > $A/aparencia.conf
sudo sh -c 'cat /home/teste/k.txt /home/teste/sysp.txt | backup restore /home/teste/Backup/s.sbk teste' | grep -c "^pendente"
echo "R:pendente=$(sudo ls /var/lib/shield-backup/pendente | grep -c "^contas$") $(grep -c "^outra:" /etc/passwd)"
sudo backup aplicar | grep -c "^ok"; echo "R:aplicado=$(sudo ls /var/lib/shield-backup | grep -c pendente)"; sudo backup aplicar; echo "R:aplicar2=$?"
H2=$(sudo grep "^outra:" /etc/shadow); echo "R:contas=$(grep -c "^outra:" /etc/passwd) $([ -n "$H1" ] && [ "$H1" = "$H2" ] && echo mesma) $(head -n 1 $A/aparencia.conf)"
cat ~/k.txt ~/sysp.txt | backup create teste ~/Backup/u.sbk > /dev/null; echo "R:userparts=$(cat ~/k.txt | backup info ~/Backup/u.sbk | grep -c "$(echo -e 'sistema\t2\t')")"
echo -e 'sistema\tconta' > ~/sysc.txt; echo "R:ownconta=$(cat ~/k.txt ~/sysc.txt | backup restore ~/Backup/u.sbk teste | grep -c "$(echo -e '^contas\tconta\t1')")"
echo -e 'sistema\tcontas' > ~/sysx.txt; cat ~/k.txt ~/sysx.txt | backup restore ~/Backup/s.sbk teste > /dev/null; echo "R:contasuser=$?"
cp ~/k.txt $A/auto.chave; echo galeria > $A/auto.selecao; echo -e 'frequencia=1\nultimo=0' > $A/auto.conf
sudo backup auto; echo "R:auto=$(ls ~/Backup | grep -c "^automatico.sbk$") $(grep -c "Backup automático feito" /data/System/teste/shield-notify/avisos.tsv)"
echo "R:autoinfo=$(cat ~/k.txt | backup info ~/Backup/automatico.sbk | grep -c "$(echo -e '^item\tgaleria')")"
rm ~/Backup/automatico.sbk; grep ultimo $A/auto.conf > ~/u.txt; echo frequencia=3 > $A/auto.conf; cat ~/u.txt >> $A/auto.conf
sudo backup auto; echo "R:autonotdue=$(ls ~/Backup | grep -c automatico)"
echo -e 'frequencia=3\nultimo=0' > $A/auto.conf; echo 1 > $A/auto.rodando; sudo backup auto; echo "R:autolock=$(ls ~/Backup | grep -c automatico)"
backup auto teste > /dev/null; echo "R:autobusy=$?"
rm $A/auto.rodando; backup auto teste > /dev/null; echo "R:autonow=$(ls ~/Backup | grep -c "^automatico.sbk$")"
backup auto outra; echo "R:autoother=$?"
cp ~/Backup/t.sbk ~/Backup/c.sbk; backup esquecer ~/Backup/t.sbk | grep -c "^ok"; echo "R:forget=$(ls ~/Backup | grep -c '^t.sbk$') $(ls ~/Backup | grep -c '^c.sbk$')"
backup esquecer /etc/passwd > /dev/null; echo "R:forgetout=$? $(grep -c '^root:' /etc/passwd)"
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
echo "R:history=$(grep -c hello-shield /var/log/spi.history)"
sudo spi remove shield-notify > /dev/null 2>&1; echo "R:required=$?"
sudo spi remove shield-usb > /dev/null 2>&1; echo "R:usbrequired=$?"
stat /data/user/teste | grep -q "(0700/" && echo "R:datamode=ok"
ls /data/user > /dev/null 2>&1; echo "R:datalist=$?"
echo x > /data/System/teste/f && echo "R:datawrite=ok"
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
sudo disk create d1 64M > /dev/null; lsblk | grep -q "^vda" && echo "R:lsblk=ok"
sudo parted /dev/vda mklabel gpt mkpart dados ext4 1MiB 9MiB mkpart outra fat32 9MiB 100% > /dev/null
echo "R:parts=$(sudo fdisk -l /dev/vda | grep -c "^/dev/vda")"
sudo mkfs.ext4 -L dados /dev/vda1 > /dev/null; blkid /dev/vda1 | grep -q 'LABEL="dados"' && echo "R:blkid=ok"
ls -l /dev/vda1 | grep -q "^b" && echo "R:blk=ok"
sudo mkdir -p /mnt/dados; sudo mount /dev/vda1 /mnt/dados; sudo chown teste /mnt/dados
echo guardado > /mnt/dados/a.txt
seq 1 20000 > /tmp/k; for i in 1 2 3 4 5 6 7 8 9 10; do cat /tmp/k /tmp/k > /tmp/k2 && mv /tmp/k2 /tmp/k; done
cp /tmp/k /mnt/dados/grande.txt 2> /dev/null; echo "R:full=$?"
rm -f /mnt/dados/grande.txt /tmp/k
sudo parted /dev/vda resizepart 1 2MiB > /dev/null 2>&1; echo "R:busyshrink=$?"
sudo umount /mnt/dados; sudo mount /dev/vda1 /mnt/dados; echo "R:kept=$(cat /mnt/dados/a.txt)"
sudo umount /mnt/dados
disk create x 10M > /dev/null 2>&1; echo "R:diskuser=$?"
lsblk | grep -q "disk attach sda" && echo "R:usbidle=ok"
sudo fdisk -l /dev/sda > /dev/null 2>&1; echo "R:usbread=$?"
sudo disk attach sda > /dev/null; echo "R:usbattach=$?"
sudo parted -s /dev/sda mklabel msdos mkpart a fat32 1MiB 40MiB mkpart b fat32 40MiB 100% > /dev/null
sudo mkfs.fat -L PENDRIVE /dev/sda1 | grep -q FAT32 && echo "R:usbfat32=ok"
sudo mkfs -t vfat /dev/sda2 | grep -q FAT16 && echo "R:usbfat16=ok"
blkid /dev/sda1 | grep -q 'LABEL="PENDRIVE"' && echo "R:usbblkid=ok"
sudo mkfs.ext4 /dev/sda2 > /dev/null 2>&1; echo "R:usbext4=$?"
sudo mkdir /mnt/p16
sudo mount /dev/sda2 /mnt/p16 > /dev/null; echo "R:usbmount=$?"
echo dezesseis > "/mnt/p16/Música antiga.txt"; ls /mnt/p16 | grep -q "Música antiga.txt" && echo "R:fat16write=ok"
sudo parted -s /dev/sda mklabel gpt > /dev/null 2>&1; echo "R:fatbusytable=$?"
sudo umount /dev/sda2; echo "R:fat16umount=$?"
sudo parted -s /dev/sda mklabel gpt mkpart dados fat32 1MiB 60% mkpart linux ext4 60% 100% > /dev/null
sudo mkfs.vfat -F -L GPTDRIVE /dev/sda1 > /dev/null
echo "R:usbgpt=$(sudo fdisk -l /dev/sda | grep -c "^/dev/sda")"
sudo mkdir /mnt/pen
sudo mount /dev/sda1 /mnt/pen > /dev/null; echo "R:fatmount=$?"
mount | grep -q "/dev/sda1 em /mnt/pen tipo vfat" && echo "R:fatlisted=ok"
mkdir /mnt/pen/Fotos; echo "R:fatmkdir=$?"
echo vendas > "/mnt/pen/Relatório de vendas 2026.txt"
seq 1 400000 > /mnt/pen/numeros.txt; echo "R:fatbig=$?"
ls -l /mnt/pen | grep numeros.txt | grep teste | grep -q 2688895 && echo "R:fatowner=ok"
mv "/mnt/pen/Relatório de vendas 2026.txt" /mnt/pen/Fotos/; echo "R:fatmv=$?"
echo x > '/mnt/pen/a?b'; echo "R:fatbadname=$?"
sudo disk eject sda > /dev/null 2>&1; echo "R:fatejectbusy=$?"
df /mnt/pen | grep /mnt/pen | grep sda1 | grep -q vfat && echo "R:fatdf=ok"
sudo umount /mnt/pen; echo "R:fatumount=$?"
sudo mount /dev/sda1 /mnt/pen > /dev/null
cat "/mnt/pen/Fotos/Relatório de vendas 2026.txt" | grep -q vendas && echo "R:fatpersist=ok"
[ "$(seq 1 400000 | sha256sum | cut -c1-64)" = "$(sha256sum /mnt/pen/numeros.txt | cut -c1-64)" ] && echo "R:fatsame=ok"
full=0; for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do cp /mnt/pen/numeros.txt /mnt/pen/cheio$i 2>/dev/null || full=1; done; echo "R:fatfull=$full"
rm -f /mnt/pen/cheio*; echo "R:fatrm=$?"
rmdir /mnt/pen/Fotos > /dev/null 2>&1; echo "R:fatrmdirfull=$?"
sudo disk eject -f sda > /dev/null; echo "R:fatejectf=$?"
sudo disk attach sda > /dev/null
sudo disk eject sda > /dev/null; lsblk | grep -q "disk attach sda" && echo "R:usbeject=ok"
sxinfo | grep -q "sgl softpipe" && echo "R:sxinfo=ok"
sxglgears -o /home/teste/g.png -f 2 > /dev/null; echo "R:glpng=$?"
sxdemo toro -s 64x48 -o /home/teste/toro.png > /dev/null; echo "R:gltoro=$?"
sxglgears -t -f 1 -s 40x20 > /home/teste/t.txt; grep -q "38;5;" /home/teste/t.txt && echo "R:glansi=ok"
sxdemo nada > /dev/null 2>&1; echo "R:glbad=$?"
glxgears 2> /dev/null; a=$?; gldemo 2> /dev/null; echo "R:oldgl=$a,$?"
echo '<title>Teste</title><p>Ol&aacute; <a href="https://b.org/x?utm_source=y&id=1">link</a></p><ul><li>um<li>dois</ul><p style="display:none">oculto</p>' > /home/teste/p.html
sxweb -d file:///home/teste/p.html > /home/teste/w.txt 2> /dev/null; echo "R:sxweb=$?"
grep -q "Olá link[1]" /home/teste/w.txt && echo "R:sxwebtext=ok"
grep -q "https://b.org/x?id=1" /home/teste/w.txt && echo "R:sxwebclean=ok"
grep -q "oculto" /home/teste/w.txt || echo "R:sxwebhidden=ok"
grep -q "dois" /home/teste/w.txt && echo "R:sxweblist=ok"
mkdir -p /tmp/l/Download /tmp/l/Mídia /tmp/l/Área /tmp/l/um-nome-de-pasta-bem-comprido-mesmo; ls /tmp/l
sudo useradd bia > /dev/null
senha-bia1
senha-bia1
echo "Oi bia, From aqui" | mail -s "Ola" bia; echo "R:mailsend=$?"
echo x | mail -s y ninguem > /dev/null 2>&1; echo "R:mailnouser=$?"
echo x | mail fulano@gmail.com > /dev/null 2>&1; echo "R:mailext=$?"
cat /var/mail/bia > /dev/null 2>&1; echo "R:mailother=$?"
stat /var/mail/bia | grep -q "(0600/" && echo "R:mailmode=ok"
echo "R:mailaudit=$(sudo grep -c event=mail /var/log/audit.log)"
echo "Para mim" | mail -s "Eu" teste; mail | grep -q " Eu" && echo "R:maillist=ok"
mail 1 | grep -q "^Para mim" && echo "R:mailread=ok"
mail -d 1 > /dev/null; mail | grep -q "Nenhum email" && echo "R:maildel=ok"
sudo spi remove hello-shield > /dev/null
exit
IN
cat > "$WORK/boot3.txt" <<'IN'
teste
segredo1
spi info hello-shield > /dev/null; echo "R:gone=$?"
echo "R:calc=$(spi info app-calculator | grep 1.0.9)"
echo "R:videoretired=$(grep -c '^app-video$' /etc/spi/retired) $(grep -c '^app-video$' /etc/spi/preinstall)"
sudo sh -c 'echo x > /usr/share/applications/video.app; sh /usr/lib/shield-base/postinstall; echo app-calculator >> /etc/spi/retired; spi preinstall; spi preinstall'
segredo1
ls /usr/share/applications/video.app > /dev/null 2>&1; echo "R:videoapp=$?"
spi info app-calculator > /dev/null; echo "R:retired=$?"
exit
IN
run "$WORK/boot1.txt" > "$WORK/out1.txt"
python3 - "$WORK/data/rootfs/home/teste/ext" <<'PY'
# normal and malicious files for the extract command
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
truncate -s 64M "$WORK/data/private/usb-sda.img"  # plays a pen drive (hal_host.c)
run "$WORK/boot2.txt" > "$WORK/out2.txt"
# simulates the system update: a new version of an app arrives
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/novo.zip" "$WORK/keys" "$WORK/dex" 9 2>/dev/null
python3 -c "import sys,zipfile; open(sys.argv[2],'wb').write(zipfile.ZipFile(sys.argv[1]).read('var/cache/spi/app-calculator-1.0.9.spi'))" "$WORK/novo.zip" "$WORK/data/rootfs/var/cache/spi/app-calculator-1.0.9.spi"
run "$WORK/boot3.txt" > "$WORK/out3.txt"

fail=0
expect() {
  # results start at column zero: otherwise the pattern would match the echo of the command
  local pat="$2"; case "$pat" in R:*) pat="^$pat";; esac
  if grep -q -- "$pat" "$WORK/$1"; then echo "ok     $3"; else echo "FAILED $3 (expected: $2)"; fail=1; fi
}
expect out1.txt "Conta 'teste' criada" "first boot assistant creates the user"
expect out1.txt "pre-instalado hello-shield" "base packages preinstalled on boot"
expect out1.txt "\[ OK \] spid" "init services"
expect out2.txt "R:whoami=teste" "login and shell"
expect out2.txt "R:shadow=1" "regular user cannot read /etc/shadow"
expect out2.txt "^1$" "sudo reads /etc/shadow with PBKDF2 hash"
expect out2.txt "R:jail=/" "path jail"
expect out2.txt "R:meta=1" "meta.db is inaccessible"
expect out2.txt "R:audit_write=1" "audit log is immutable even for root"
expect out2.txt "R:pkgs= *18 *$" "spi list"
expect out2.txt "R:hello=ok" "program from a .spi package"
expect out2.txt "R:cap_denied=ok" "package without permission cannot read sensors"
expect out2.txt "R:location=1" "location off for privacy"
expect out2.txt "R:fw=1" "firewall blocks by default"
expect out2.txt "R:vault_plain=1" "vault stores no plain text"
expect out2.txt "R:vault=dado-secreto" "vault encrypts and decrypts"
expect out2.txt "R:keyform=0" "backup key: 20 letters, digits and symbols, nothing that looks alike"
expect out2.txt "R:nosymbols=1" "a key without symbols is not one of them"
expect out2.txt "R:info=1" "backup info lists what the backup holds"
expect out2.txt "R:scanskip=000 1" "the data of the system itself (shield-ui, system-update) and where videos stopped (app-gallery) are not offered in a backup"
expect out2.txt "R:cache=0 R:progname=[1-9][0-9]* R:checking=[1-9][0-9]*" "~/.cache stays out; while restoring, the item and the file coming back are said"
expect out2.txt "R:nokeys=0" "no key is kept on this phone after a backup"
expect out2.txt "R:emptykey=2 0" "without the key typed, the backup does not open"
expect out2.txt "R:oldkeys=0" "the keys an older version kept are erased"
expect out2.txt "R:forget=0 1" "backup esquecer deletes only the backup asked for"
expect out2.txt "R:forgetout=13 1" "backup esquecer touches nothing outside the Backup folder of the account"
expect out2.txt "R:sbkfile=t.sbk" "backup creates the file in Backup"
expect out2.txt "R:sbk_plain=1" "the backup holds no plain text"
expect out2.txt "R:wrongkey=2" "a wrong key does not open the backup"
expect out2.txt "R:cut=[23] mudado" "a cut backup is refused before anything is written"
expect out2.txt "R:restored=doc-secreto foto-um" "restore puts the files back"
expect out2.txt "R:sysrestore=13" "Privacidade only comes back with an administrator"
expect out2.txt "R:nodigits=1" "a key without digits is not of the form of backup key"
expect out2.txt "R:pendente=1 0" "the parts of the whole phone wait for the next start"
expect out2.txt "R:aplicado=0" "backup aplicar applies them and clears what was waiting"
expect out2.txt "R:aplicar2=0" "with nothing waiting, backup aplicar does nothing"
expect out2.txt "R:ownconta=1" "one's own password comes back without an administrator"
expect out2.txt "R:contasuser=13" "the other accounts only come back with an administrator"
expect out2.txt "R:contas=1 mesma tema=claro" "an account that is gone comes back with its password, and the appearance of the backup comes back"
expect out2.txt "R:userparts=1" "without an administrator, one's own password and the appearance go, the other accounts do not"
expect out2.txt "R:auto=1 1" "an automatic backup that is due is made, with a notice for the person"
expect out2.txt "R:autoinfo=1" "the automatic backup opens with the kept key and holds what was chosen"
expect out2.txt "R:autonotdue=0" "an automatic backup is not made again before its time"
expect out2.txt "R:autolock=0" "an automatic backup that is running is not started twice"
expect out2.txt "R:autobusy=1" "Fazer agora while one is running says so (the app does not wait forever)"
expect out2.txt "R:autonow=1" "Fazer agora makes the automatic backup of the person"
expect out2.txt "R:autoother=13" "nobody runs the automatic backup of another account"
expect out2.txt "R:arith=42" "shell arithmetic"
expect out2.txt "123 R:for" "for loop"
expect out2.txt "R:if=ok" "if/then/fi"
expect out2.txt "R:notfound=127" "missing command"
expect out2.txt "R:unsigned=1" "unsigned package refused"
expect out2.txt "R:tapp=ok" "signed and trusted package installed"
expect out2.txt "R:verify=0" "package integrity"
expect out2.txt "R:history=2" "installing and removing go to the update history"
expect out2.txt "R:usbrequired=1" "shield-usb is a part of the system"
expect out2.txt "R:su=root" "su makes an administrator root with their own password"
expect out2.txt "R:required=1" "shield-notify is a part of the system"
expect out2.txt "R:datamode=ok" "only the account sees its folder in /data"
expect out2.txt "R:datalist=1" "/data does not show who has an account"
expect out2.txt "R:datawrite=ok" "the account writes the data of its apps"
expect out2.txt "Shield OS is off" "clean shutdown"
expect out2.txt "R:opt=ok" "package installed in /opt works"
expect out2.txt "R:optgone=1" "removing cleans the chosen folder"
expect out2.txt "R:homepkg=ok" "package installed in the home folder works"
expect out2.txt "R:swap=12[67]" "program replaced in the home folder does not run"
expect out2.txt "R:badprefix=1" "system folder refused"
expect out2.txt "^conteudo um" "zip and extract"
expect out2.txt "R:zip=ok" "identical content after compressing and extracting"
expect out2.txt "^oi-zip" "extracts a zip from another program"
expect out2.txt "^oi-tar" "extracts tar.gz"
expect out2.txt "extract: slip.zip: recusado" "zip that leaves the folder is refused"
expect out2.txt "extract: slip.tar: recusado" "tar that leaves the folder is refused"
expect out2.txt "extract: bomba.zip: arquivo grande demais" "decompression bomb refused"
expect out2.txt "extract: corta.zip: arquivo corrompido" "truncated zip refused"
expect out2.txt "R:mente.zip=1" "zip with a fake size refused"
expect out2.txt "R:slip=1" "nothing written outside the folder"
expect out2.txt "R:lsblk=ok" "a virtual disk shows up in lsblk"
expect out2.txt "R:parts=2" "parted makes a GPT table with two partitions"
expect out2.txt "R:blkid=ok" "mkfs.ext4 sets the label that blkid shows"
expect out2.txt "R:blk=ok" "partitions are block devices in /dev"
expect out2.txt "R:full=1" "a partition does not take more than its size"
expect out2.txt "R:busyshrink=1" "a mounted partition is not resized"
expect out2.txt "R:kept=guardado" "files stay after unmounting and mounting again"
expect out2.txt "R:diskuser=1" "only the administrator creates disks"
expect out2.txt "R:usbidle=ok" "a pen drive with Android shows up in lsblk"
expect out2.txt "R:usbread=0" "root reads the table of a pen drive"
expect out2.txt "R:usbattach=0" "disk attach takes the pen drive"
expect out2.txt "R:usbfat32=ok" "mkfs formats a pen drive partition in FAT32"
expect out2.txt "R:usbfat16=ok" "a small partition gets FAT16"
expect out2.txt "R:usbblkid=ok" "blkid reads the label from the pen drive"
expect out2.txt "R:usbext4=1" "pen drives are formatted only in FAT"
expect out2.txt "R:usbmount=0" "a FAT16 partition of the pen drive is mounted by Shield OS"
expect out2.txt "R:fat16write=ok" "a long name is written in FAT16"
expect out2.txt "R:fatbusytable=1" "the table of a mounted pen drive does not change"
expect out2.txt "R:fat16umount=0" "umount /dev/sda2 unmounts the pen drive"
expect out2.txt "^Download  Mídia  um-nome-de-pasta-bem-comprido-mesmo  Área$" "ls columns are as wide as their own names (accents count as one)"
expect out2.txt "R:sxinfo=ok" "sxinfo shows the Shield GL renderer"
expect out2.txt "R:glpng=0" "sxglgears writes a PNG frame"
expect out2.txt "R:gltoro=0" "sxdemo draws another scene in another size"
expect out2.txt "R:glansi=ok" "sxglgears draws in the Terminal with colors"
expect out2.txt "R:glbad=2" "an unknown scene is refused"
expect out2.txt "R:oldgl=127,127" "the old names glxgears and gldemo are gone"
expect out2.txt "R:sxweb=0" "sxweb -d opens a local page"
expect out2.txt "R:sxwebtext=ok" "the page as text, with entities and numbered links"
expect out2.txt "R:sxwebclean=ok" "tracking parameters leave the links"
expect out2.txt "R:sxwebhidden=ok" "display:none is not shown"
expect out2.txt "R:sxweblist=ok" "lists without closing tags"
expect out2.txt "R:fatmount=0" "mount /dev/sda1 opens the FAT32 with Shield OS's own driver"
expect out2.txt "R:fatlisted=ok" "mount lists the FAT32 of the pen drive"
expect out2.txt "R:fatmkdir=0" "a folder is made in the FAT32"
expect out2.txt "R:fatbig=0" "a 2.6 MB file is written in the FAT32"
expect out2.txt "R:fatowner=ok" "the files of the FAT belong to who asked for the mount"
expect out2.txt "R:fatmv=0" "mv moves a long name between FAT folders"
expect out2.txt "R:fatbadname=1" "names FAT does not allow are refused"
expect out2.txt "R:fatejectbusy=1" "a mounted pen drive is not ejected"
expect out2.txt "R:fatdf=ok" "df shows the use of the FAT32"
expect out2.txt "R:fatumount=0" "the FAT32 is unmounted"
expect out2.txt "R:fatpersist=ok" "the files stay after mounting again"
expect out2.txt "R:fatsame=ok" "the content read back is the same (sha256)"
expect out2.txt "R:fatfull=1" "a full pen drive gives an error"
expect out2.txt "R:fatrm=0" "rm frees the space"
expect out2.txt "R:fatrmdirfull=1" "rmdir refuses a folder with files"
expect out2.txt "R:fatejectf=0" "disk eject -f unmounts and ejects"
expect out2.txt "R:usbgpt=2" "parted writes a GPT table on the pen drive"
expect out2.txt "R:usbeject=ok" "disk eject gives the pen drive back"
expect out2.txt "R:mailsend=0" "local mail is delivered to another account"
expect out2.txt "R:mailnouser=1" "mail to an account that does not exist is refused"
expect out2.txt "R:mailext=1" "the mail command sends only to local accounts"
expect out2.txt "R:mailother=1" "nobody reads the mailbox of another account"
expect out2.txt "R:mailmode=ok" "the mailbox is only for its owner"
expect out2.txt "R:mailaudit=[1-9]" "deliveries go to the audit log"
expect out2.txt "R:maillist=ok" "mail lists the mailbox"
expect out2.txt "R:mailread=ok" "mail N reads an email"
expect out2.txt "R:maildel=ok" "mail -d erases an email"
expect out2.txt "cat: /nada: no such file or directory" "commands in English"
expect out2.txt "cat: /nada: arquivo ou diretorio inexistente" "commands in Portuguese"
expect out2.txt "OUTGOING FIREWALL" "manual in English"
expect out3.txt "R:gone=1" "removed package does not come back on the next boot"
expect out3.txt "R:calc=.*1.0.9" "base package is updated"
expect out3.txt "R:videoretired=1 0" "the Video app left the system: it is in /etc/spi/retired, not in preinstall"
expect out3.txt "R:videoapp=1" "the script of shield-base takes the shortcut of the Video app out of the menu (the old spi runs it)"
expect out3.txt "R:retired=1" "spi preinstall removes an installed package that left the system, and it does not come back"
# the drive really has what was written: GPT with both headers and their checksums, FAT32 in the first partition
python3 - "$WORK/data/private/usb-sda.img" <<'PY' && echo "ok     the pen drive image has a valid GPT and FAT32" || { echo "FAILED the pen drive image has a valid GPT and FAT32"; fail=1; }
import struct, sys, zlib
f = open(sys.argv[1], "rb").read()
n = len(f) // 512
def header(lba):
    h = f[lba * 512:(lba + 1) * 512]
    assert h[:8] == b"EFI PART", "signature"
    hs, crc = struct.unpack("<II", h[12:20])
    c = bytearray(h[:hs]); c[16:20] = bytes(4)
    assert zlib.crc32(bytes(c)) == crc, "header crc"
    at, count, size, ecrc = struct.unpack("<QIII", h[72:92])
    e = f[at * 512:at * 512 + count * size]
    assert zlib.crc32(e) == ecrc, "entries crc"
    return e
e1, e2 = header(1), header(n - 1)
assert e1 == e2 and f[450] == 0xEE, "copies and protective MBR"
first, last = struct.unpack("<QQ", e1[32:48])
b = f[first * 512:first * 512 + 512]
assert b[82:87] == b"FAT32" and b[71:79] == b"GPTDRIVE" and b[510:512] == b"\x55\xaa", "FAT32 boot sector"
assert struct.unpack("<I", b[28:32])[0] == first, "hidden sectors"
fat = f[(first + 32) * 512:(first + 32) * 512 + 12]
assert struct.unpack("<II", fat[:8]) == (0x0FFFFFF8, 0x0FFFFFFF), "FAT"  # the root (cluster 2) may have grown
# what the kernel wrote: both FATs equal, the long name in UTF-16, the content of numeros.txt
spc, rsvd, nf = b[13], struct.unpack("<H", b[14:16])[0], b[16]
fsz = struct.unpack("<I", b[36:40])[0]
f1 = f[(first + rsvd) * 512:(first + rsvd + fsz) * 512]
f2 = f[(first + rsvd + fsz) * 512:(first + rsvd + 2 * fsz) * 512]
assert nf == 2 and f1 == f2, "both FATs are equal"
part = f[first * 512:(last + 1) * 512]
assert "Relat".encode("utf-16-le") in part and "ório d".encode("utf-16-le") in part, "long name in UTF-16"
data = (first + rsvd + nf * fsz) * 512
def chain(c):
    while c < 0x0FFFFFF8:
        yield c
        c = struct.unpack("<I", f1[c * 4:c * 4 + 4])[0] & 0x0FFFFFFF
def read_dir(c):
    out = {}
    raw = b"".join(f[data + (k - 2) * spc * 512:data + (k - 1) * spc * 512] for k in chain(c))
    for i in range(0, len(raw), 32):
        e = raw[i:i + 32]
        if e[0] == 0: break
        if e[0] == 0xE5 or e[11] == 0x0F: continue
        out[e[:11]] = (struct.unpack("<H", e[20:22])[0] << 16 | struct.unpack("<H", e[26:28])[0], struct.unpack("<I", e[28:32])[0])
    return out
root = read_dir(struct.unpack("<I", b[44:48])[0])
c, size = root[b"NUMEROS TXT"]
body = b"".join(f[data + (k - 2) * spc * 512:data + (k - 1) * spc * 512] for k in chain(c))[:size]
assert body == "".join(f"{i}\n" for i in range(1, 400001)).encode(), "content"
assert not any(k.startswith(b"CHEIO") for k in root), "removed files"
PY
# the frame of sxglgears: a real PNG, 320x240, with the three gears (red, green and blue) on a dark background
python3 - "$WORK/data/rootfs/home/teste/g.png" <<'PY' && echo "ok     sxglgears draws the three gears (PNG checked)" || { echo "FAILED sxglgears draws the three gears (PNG checked)"; fail=1; }
import struct, sys, zlib
f = open(sys.argv[1], "rb").read()
assert f[:8] == b"\x89PNG\r\n\x1a\n", "signature"
w, h, depth, kind = struct.unpack(">IIBB", f[16:26])
assert (w, h, depth, kind) == (320, 240, 8, 2), "header"
at, data = 8, b""
while at < len(f):
    n, t = struct.unpack(">I4s", f[at:at + 8])
    body = f[at + 8:at + 8 + n]
    assert zlib.crc32(t + body) == struct.unpack(">I", f[at + 8 + n:at + 12 + n])[0], "crc"
    if t == b"IDAT": data += body
    at += 12 + n
raw = zlib.decompress(data)
assert len(raw) == h * (w * 3 + 1), "size"
red = green = blue = dark = 0
for y in range(h):
    row = raw[y * (w * 3 + 1) + 1:(y + 1) * (w * 3 + 1)]
    for x in range(0, w * 3, 3):
        r, g, b = row[x], row[x + 1], row[x + 2]
        if r > 120 and g < 80 and b < 80: red += 1
        elif g > 120 and r < 80 and b < 120: green += 1
        elif b > 150 and r < 120 and g < 120: blue += 1
        elif r < 40 and g < 40 and b < 50: dark += 1
assert red > 3000 and green > 1000 and blue > 1000 and dark > 10000, (red, green, blue, dark)
PY
# Ajustes > Restaurar (factory-reset), on a copy so the checks above keep their files: everything of the people goes
# (accounts, folders, mail, disks, programs and keys they installed), the backups go to the next account
cp -a --sparse=always "$WORK/data" "$WORK/data4"
cat > "$WORK/boot4.txt" <<'IN'
teste
segredo1
echo guardado > ~/Backup/guardar.sbk
factory-reset -y; echo "R:frnoroot=$?"
sudo factory-reset -y
segredo1
exit
IN
cat > "$WORK/boot5.txt" <<'IN'
nova
segredo2
segredo2
nova
segredo2
echo "R:frusers=$(grep -c ':x:' /etc/passwd) $(grep -c '^nova:' /etc/passwd) $(ls /home | wc -l) $(ls /home)"
echo "R:frkept=$(ls ~/Backup | grep -c guardar.sbk)"
echo "R:frgone=$(ls /var/mail | wc -l) $(ls /var/lib/disks | wc -l) $(ls /data/user | wc -l)"
echo "R:frtapp=$(spi list | grep -c t-app) $(spi list | grep -c shield-base)"
echo "R:frtrust=$(ls /etc/spi/trusted.d | wc -l) $(ls /etc/spi/trusted.d)"
echo "R:frfstab=$(grep -vc '^#' /etc/fstab)"
exit
IN
timeout 300 "$HOST" --zip "$WORK/shieldos.zip" --data "$WORK/data4" < "$WORK/boot4.txt" 2>&1 | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g' > "$WORK/out4.txt"
timeout 300 "$HOST" --zip "$WORK/shieldos.zip" --data "$WORK/data4" < "$WORK/boot5.txt" 2>&1 | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g' > "$WORK/out5.txt"
expect out4.txt "R:frnoroot=1" "factory-reset needs root"
expect out4.txt "sistema restaurado: [1-9][0-9]* programas removidos, [1-9][0-9]* backups guardados" "factory-reset erases what is of the people and keeps the backups"
expect out5.txt "Conta 'nova' criada" "after factory-reset the system asks for an account again, without being installed again"
expect out5.txt "R:frusers=3 1 *1 *nova" "only the new account is left"
expect out5.txt "R:frkept=1" "the kept backups are in the Backup folder of the new account"
expect out5.txt "R:frgone= *0 *0 *0 *$" "mail, disks and the data of the apps are gone"
expect out5.txt "R:frtapp=0 1" "programs installed by the people go, the base ones stay"
expect out5.txt "R:frtrust= *1 *shield-official.pub *$" "only the key of Shield OS is trusted"
expect out5.txt "R:frfstab=0" "the disks of the people are not mounted any more"
if [ $fail -ne 0 ]; then echo "--- output ---"; tail -80 "$WORK/out2.txt"; tail -40 "$WORK/out4.txt" "$WORK/out5.txt"; fi
exit $fail
