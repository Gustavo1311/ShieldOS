# Login do Outlook e do Gmail sem senha de app

O Email entra no Outlook e no Gmail pela página do próprio provedor (OAuth 2 com PKCE). Para isso, cada
provedor precisa de um app registrado, e o ID desse app vai em `/etc/shield/email-oauth.conf`:

```
microsoft.id=<ID do aplicativo (cliente) da Microsoft>
google.id=<ID do cliente do Google>
google.secret=<chave secreta do cliente do Google>
```

Sem o ID, o Email avisa que o login não está configurado. Gmail continua entrando com senha de app.

## Microsoft (Outlook / Hotmail)
1. Em portal.azure.com, abra "Registros de aplicativo" e toque em "Novo registro".
2. Em "Tipos de conta com suporte", escolha contas de qualquer organização e contas pessoais da Microsoft.
3. Em "Autenticação", adicione a plataforma "Aplicativos móveis e da área de trabalho" com a URL
   `https://login.microsoftonline.com/common/oauth2/nativeclient`, e ligue "Permitir fluxos de cliente público".
4. Em "Permissões de API", adicione do Microsoft Graph as permissões delegadas `IMAP.AccessAsUser.All`,
   `SMTP.Send`, `offline_access`, `openid` e `email`.
5. O "ID do aplicativo (cliente)" vai em `microsoft.id`. Não há segredo.

A página da Microsoft abre dentro do Email, numa janela própria. Cookies e dados dela são apagados ao fechar.

## Google (Gmail)
1. Em console.cloud.google.com, crie um projeto e ative a "Gmail API".
2. Em "Tela de consentimento OAuth", escolha "Externo" e adicione as contas que vão entrar em "Usuários de teste".
   Até o Google verificar o app, só essas contas (até 100) entram, e a página mostra "app não verificado".
3. Em "Credenciais", crie um "ID do cliente OAuth" do tipo "App para computador".
4. O ID vai em `google.id`, e a chave secreta em `google.secret`. Ela vai em toda cópia do app, então não é
   segredo de verdade.

O Google não aceita login em página embutida em apps, então a página abre no Véu, numa janela só para isso:
o JavaScript fica ligado só nela, nada dela fica guardado, e o Véu devolve o endereço de volta
(`http://127.0.0.1:<porta>/`) ao Email sem abri-lo. O Google pode recusar o Véu ("este navegador pode não ser
seguro"). Nesse caso, use "Usar senha de app".
