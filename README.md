# ps5-twitch-live

Transmita a tela do PS5 direto para a **Twitch** (ou qualquer servidor RTMP/RTMPS), sem PSN,
sem PC e sem placa de captura. Um payload `.elf` para consoles com homebrew, controlado por
um painel web no celular ou no PC.

- Vídeo H.264 e áudio AAC **codificados pelo próprio PS5** (sem custo de CPU), 720p/1080p a 30/60 fps.
- **RTMPS** com certificado verificado, nos parâmetros recomendados pela Twitch
  (CBR, keyframe a cada 2 s, AAC-LC até 160 kbps).
- Continua no ar ao abrir ou fechar jogos; reconecta sozinho se a rede cair.
- **Bitrate adaptativo** para Wi-Fi: reduz quando a rede não aguenta, volta quando estabiliza.
- **Atalho no controle** (configurável) para iniciar e parar a live dentro do jogo.
- Chave da transmissão guardada criptografada e presa ao console.

## Instalação

1. Baixe `ps5-twitch-live.elf` e envie ao seu carregador (`elfldr`, porta 9021, ou o Payload Manager).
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
| Iniciar ao carregar o payload | Começa a live assim que o payload é enviado. |
| Iniciar quando um jogo abrir | Começa a live quando um jogo é aberto (se estiver parada). |
| Atalho no controle | Escolha a combinação (ex.: **R1 + R2 + ↑**) e o tempo segurando; dispara dentro do jogo e alterna iniciar/parar. |

Sem nenhum jogo aberto, a live segue com áudio em silêncio. A troca de jogo causa um corte
de 1–2 s no vídeo.

**Teste sem aparecer ao vivo:** acrescente `?bandwidthtest=true` ao final da chave. A Twitch
recebe e mede o sinal (veja no Twitch Inspector), mas não exibe a live.

**Servidor próprio:** em Servidor → Personalizado, use qualquer `rtmp://` ou `rtmps://`.
Para testar na rede local: [docs/mediamtx.md](docs/mediamtx.md).

## Solução de problemas

- **"falha ao abrir a captura de vídeo"**: outra transmissão está usando a captura (Go Live do
  ps5-discord-ng, Share Play, Remote Play) ou ela ficou presa. Encerre a outra e, se persistir,
  reinicie o console.
- **Live travando ou "rede lenta"**: use cabo ou 720p60, deixe o bitrate adaptativo ligado.
- **Atalho indisponível**: o painel mostra o motivo; o log (`Ver log`) tem os detalhes.
- **Logs**: no painel, "Ver log" e "Log anterior" (a execução anterior, útil depois de uma
  queda), ou por FTP em `/data/ps5-twitch-live/ps5-twitch-live.log` e `.log.prev`.
  A chave nunca aparece no log.
- **Encerrar o payload**: rodapé do painel → "Encerrar payload".

Arquivos em `/data/ps5-twitch-live/`: `settings.ini` (configurações), `vault.bin` (chave,
AES-256-GCM), logs. Segurança: o painel não tem senha — qualquer pessoa na sua rede local
pode iniciar/parar ou trocar a chave (nunca lê-la de volta).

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
