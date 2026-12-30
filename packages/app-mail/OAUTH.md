# Login do Outlook e do Gmail sem senha de app

O Email entra no Outlook e no Gmail pela página do próprio provedor (OAuth 2 com PKCE). Para isso, cada
provedor precisa de um app registrado. Os do Shield OS ("Shield OS Email") vêm no pacote, em
`/usr/share/app-mail/oauth.conf`. O build grava a chave do Google em hexadecimal (`hex:...`), porque os pacotes publicados não são comprimidos:

```
microsoft.id=<ID do aplicativo (cliente) da Microsoft>
google.id=<ID do cliente do Google>
google.secret=@GOOGLE_OAUTH_SECRET@
```

A chave do Google não fica no código: o build troca `@GOOGLE_OAUTH_SECRET@` pelo Secret `GOOGLE_OAUTH_SECRET`
do repositório ShieldApp (variável `SHIELD_GOOGLE_OAUTH_SECRET` do `mkrootfs`). O GitHub procura chaves do Google
em repositórios públicos e o Google pode desativá-las. Sem o Secret (um build local), o Gmail entra só com senha
de app.

Um administrador pode trocar qualquer valor em `/etc/shield/email-oauth.conf`, no mesmo formato: o que estiver lá
vale mais que o do pacote, e um valor vazio (`microsoft.id=`) desliga aquele login. Sem o ID, o Email avisa que o
login não está configurado.

## Microsoft (Outlook / Hotmail)
1. Uma conta pessoal (@outlook.com) só registra apps dentro de um diretório: crie a conta gratuita do Azure, que
   cria o "Diretório Padrão" (o cartão só confirma a identidade; registrar apps é do Entra ID gratuito).
2. Em portal.azure.com, abra "Registros de aplicativo" e toque em "Novo registro".
3. Em "Tipos de conta com suporte", escolha contas de qualquer organização e contas pessoais da Microsoft. Se o
   registro ficou em "Somente minha organização", troque no "Manifesto": `"signInAudience":
   "AzureADandPersonalMicrosoftAccount"` e, dentro de `"api"`, `"requestedAccessTokenVersion": 2`.
4. Em "URI de redirecionamento", a plataforma "Cliente público/nativo (móvel e área de trabalho)" com
   `https://login.microsoftonline.com/common/oauth2/nativeclient`. Em "Autenticação", ligue "Permitir fluxos de
   clientes públicos".
5. As permissões não precisam ficar em "Permissões de API" (num diretório sem Exchange, o "Office 365 Exchange
   Online" nem aparece): o Email pede `IMAP.AccessAsUser.All`, `SMTP.Send`, `offline_access`, `openid` e `email` no
   login, e a Microsoft pergunta à pessoa.
6. O "ID do aplicativo (cliente)" vai em `microsoft.id`. Não há segredo.

A página da Microsoft abre dentro do Email, numa janela própria. Cookies e dados dela são apagados ao fechar.

## Google (Gmail)
1. Em console.cloud.google.com, crie um projeto e ative a "Gmail API".
2. Em "Tela de consentimento OAuth", escolha "Externo", adicione os escopos `https://mail.google.com/`, `openid` e
   `email`, e as contas que vão entrar em "Usuários de teste".
   Até o Google verificar o app, só essas contas (até 100) entram, a página mostra "app não verificado" e o
   login vale 7 dias: depois a pessoa entra de novo.
3. Em "Credenciais", crie um "ID do cliente OAuth" do tipo "App para computador".
4. O ID vai em `google.id`, e a chave secreta em `google.secret`. Ela vai em toda cópia do app, então não é
   segredo de verdade.

O Google não aceita login em página embutida em apps, então a página abre no Véu, numa janela só para isso:
o JavaScript fica ligado só nela, nada dela fica guardado, e o Véu devolve o endereço de volta
(`http://127.0.0.1:<porta>/`) ao Email sem abri-lo. O Google pode recusar o Véu ("este navegador pode não ser
seguro"). Nesse caso, use "Usar senha de app".
