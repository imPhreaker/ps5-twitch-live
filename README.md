# ps5-twitch-live

Transmita a tela do PS5 direto para a **Twitch** (ou qualquer servidor RTMP/RTMPS), sem PSN,
sem PC e sem placa de captura. Um payload `.elf` para consoles com homebrew, controlado por
um painel web no celular ou no PC.

- Vídeo H.264 e áudio AAC **codificados pelo próprio PS5** (sem custo de CPU), 720p/1080p a 30/60 fps.
- **RTMPS** com certificado verificado, nos parâmetros recomendados pela Twitch
  (CBR, keyframe a cada 2 s, AAC-LC até 160 kbps).
- Continua no ar ao abrir ou fechar jogos; reconecta sozinho se a rede cair.
- **Bitrate adaptativo** para Wi-Fi: reduz quando a rede não aguenta, volta quando estabiliza.
- Sem jogo aberto, mostra a tela do sistema em vez de tela preta.
- **Gravação local** da live (VOD) no SSD interno, no M.2 de expansão, num HD externo ou pendrive.
- Ao voltar do modo de repouso, a live é encerrada (não volta a transmitir sozinha).
- **Servidor mais próximo**: mede a latência de todos os servidores da Twitch e mostra o melhor.
- **Segundo destino** simultâneo (ex.: YouTube), com reconexão independente.
- **Categoria automática na Twitch** com o jogo aberto (conexão pela sua conta, via código).
- **Senha opcional no painel.**
- Chave da transmissão guardada criptografada e presa ao console.

## Instalação

**Pelo Payload Manager (recomendado):** em Ajustes → Fontes → Adicionar fonte, cole
`https://raw.githubusercontent.com/imPhreaker/ps5-twitch-live/main/repo.json`. O ps5-twitch-live
aparece na lista; instale e rode por lá, e atualize com um toque quando sair versão nova.

**Manual:**

1. Baixe `ps5-twitch-live.elf` (em Releases) e envie ao seu carregador (`elfldr`, porta 9021, ou o Payload Manager).
2. O PS5 mostra a notificação **"painel em http://IP-DO-PS5:8100"**. Abra esse endereço
   no celular ou no PC, na mesma rede.
   - A porta 8099 é do ps5-discord-ng; se a 8100 estiver ocupada, o payload usa a próxima
     livre até a 8109 e a notificação mostra qual.
3. Em **Transmissão**, cole a chave da Twitch (painel de criador → Configurações → Transmissão →
   Chave de transmissão principal), escolha a qualidade e **Salvar**.
4. **Iniciar**. O PS5 avisa quando estiver ao vivo.

Para atualizar, basta enviar o novo `.elf`: ele substitui a cópia que estiver rodando e mantém
as configurações. O processo aparece como `twitchjb.elf` nas listas de processos.

## Uso

| Opção | O que faz |
|---|---|
| Qualidade | 720p30 (3 Mbps), 720p60 e 1080p30 (4,5 Mbps), 1080p60 (6 Mbps) — recomendações da Twitch. No Wi-Fi, prefira 720p60. |
| Reduzir o bitrate automaticamente | Ligado por padrão. Baixa 25% quando a fila de envio cresce e volta aos poucos após 2 minutos estáveis. |
| Incluir menus do sistema | Transmite a tela inteira (Home, menus). Desligado: só a camada do jogo. |
| Sem jogo aberto, mostrar a tela do sistema | Com "só o jogo", troca para a tela inteira enquanto nenhum jogo estiver aberto (evita tela preta) e volta ao abrir um jogo. Cada troca corta ~1–2 s de vídeo. |
| Iniciar ao carregar o payload | Começa a live assim que o payload é enviado. |
| Iniciar quando um jogo abrir | Começa a live quando um jogo é aberto (se estiver parada). |

**Gravação (VOD):** em "Gravação", ligue a opção e escolha a pasta. "Escolher disco" lista os
discos montados no console (SSD interno `/data`, M.2, USB) com o espaço livre; ao escolher um,
a pasta `ps5-twitch-live` é criada nele. Os arquivos são `.flv` (abrem no VLC; para MP4:
`ffmpeg -i arquivo.flv -c copy arquivo.mp4`), divididos a cada 3,8 GB (limite do FAT32) e a
gravação para sozinha se o espaço livre ficar abaixo do mínimo. A gravação recebe tudo o que a
captura produz, mesmo o que a rede descarta, e continua mesmo se a conexão com a Twitch cair.

Sem nenhum jogo aberto, a live segue com áudio em silêncio. A troca de jogo causa um corte
de 1–2 s no vídeo.

**Servidor mais próximo:** em Transmissão, "Testar servidores" lista os servidores da Twitch do
mais rápido ao mais lento; toque em um para usá-lo.

**Segundo destino:** em "Segundo destino", informe a URL (`rtmp://` ou `rtmps://`) e a chave do
outro serviço. Cada destino reconecta sozinho; se um cair, o outro segue. Dobra o upload: use cabo.

**Categoria automática:** a Twitch exige um app seu. Em dev.twitch.tv/console/apps crie um app
(tipo de cliente **Público**, URL de redirecionamento `http://localhost`), copie o Client ID para
"Conta da Twitch" no painel, salve e toque em **Conectar**: o painel mostra um código para digitar
em twitch.tv/activate. O payload nunca vê sua senha; os tokens ficam criptografados no console.
Com "Trocar a categoria da live para o jogo aberto", a categoria muda quando você troca de jogo.

**Senha do painel:** em "Segurança". Sem a senha, o painel pede login (a sessão dura 30 dias
no navegador).

**Microfone (experimental):** "Testar microfone" verifica se o payload consegue abrir o microfone
do controle e grava 3 s em `mic_probe.wav`. Só roda com a live parada; se travar o payload, o
teste fica bloqueado automaticamente no próximo início. O microfone ainda não vai para a live.

**Teste sem aparecer ao vivo:** acrescente `?bandwidthtest=true` ao final da chave. A Twitch
recebe e mede o sinal (veja no Twitch Inspector), mas não exibe a live.

**Servidor próprio:** em Servidor → Personalizado, use qualquer `rtmp://` ou `rtmps://`.
Para testar na rede local: [docs/mediamtx.md](docs/mediamtx.md).

## Solução de problemas

- **Processo `twitchjb.elf` que não fecha**: algum payload ficou preso numa chamada do sistema;
  só reiniciar o console resolve. Envie o payload de novo depois.
- **"falha ao abrir a captura de vídeo"**: outra transmissão está usando a captura (Go Live do
  ps5-discord-ng, Share Play, Remote Play) ou ela ficou presa. Encerre a outra e, se persistir,
  reinicie o console.
- **Live travando ou "rede lenta"**: use cabo ou 720p60, deixe o bitrate adaptativo ligado.
- **Repouso**: ao voltar do modo de repouso, a live que estava ativa é encerrada e o PS5 avisa;
  inicie de novo pelo painel. Se a captura ficar indisponível por mais de 1 minuto, a live também
  é encerrada.
- **Logs**: no painel, "Ver log" e "Log anterior" (a execução anterior, útil depois de uma
  queda), ou por FTP em `/data/ps5-twitch-live/ps5-twitch-live.log` e `.log.prev`.
  A chave nunca aparece no log.
- **Encerrar o payload**: rodapé do painel → "Encerrar payload".

Arquivos em `/data/ps5-twitch-live/`: `settings.ini` (configurações), `vault.bin` (chave,
AES-256-GCM), logs. Segurança: sem senha definida, qualquer pessoa na sua rede local pode
iniciar/parar ou trocar a chave (nunca lê-la de volta); defina uma em "Segurança".

## Compilação

Requer Docker. No Git Bash (Windows) ou Linux:

```bash
bash build.sh          # -> out/ps5-twitch-live.elf
bash build.sh test     # testes unitários (H.264, FLV)
bash build.sh e2e      # RTMP/RTMPS contra MediaMTX, pipeline com captura simulada,
                       # reabertura da captura, bitrate adaptativo, TLS e painel
```

A imagem (`build-env/Dockerfile`) é Ubuntu 24.04 + clang-20 + ps5-payload-sdk v0.50.
Notas técnicas e resultados dos testes no console: [docs/](docs/). O modo de teste de captura
(grava `.h264`/`.wav` por 30 s) roda quando existe `/data/ps5-twitch-live/capture.ini`.

## Créditos e licença

Baseado no [ps5-discord-ng](https://github.com/geodox/ps5-discord-ng) de **geodox** (MIT):
a captura Avcap2 (`src/avcap.c`), o carregador da LibreSSL do sistema, o vault, a detecção de
jogo e todo o conhecimento das estruturas do libSceAvcap2 vêm de lá. Licença MIT — veja
`LICENSE`. Compilado com o [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk).
