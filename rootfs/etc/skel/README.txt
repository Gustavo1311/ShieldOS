Esta e a sua pasta pessoal no Shield OS (permissao 0700: so voce acessa).

Para guardar arquivos sensiveis use o cofre:
  vault init      cria o cofre (pede uma senha)
  vault unlock    abre em ~/Vault (conteudo fica so na RAM)
  vault lock      cifra tudo de novo (ChaCha20-Poly1305)
O cofre tambem e trancado automaticamente ao sair (logout) e ao desligar.
