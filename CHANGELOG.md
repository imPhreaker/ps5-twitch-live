# Changelog

## 1.2.0-rc2 — 2026-12-16

- ReadVideo `0x81950002` ("ainda não há quadro") é lido de novo por até 2 s em vez de contar como
  captura perdida (descoberta do ps5-discord-ng 1.0.1: no FW 13.60 aparece após pedir keyframe).

## 1.2.0-rc1 — 2026-12-15

- Ao abrir um jogo, a captura é reaberta uma só vez, já no modo certo (antes eram duas, ~2 s).
- "Testar servidores": lista os servidores de ingest da Twitch com a latência medida do console.
- Segundo destino simultâneo, com fila e reconexão próprias; o bitrate adaptativo considera o
  destino mais lento; o principal não é afetado se o segundo cair.
- Conta da Twitch (login por código, app do próprio usuário) e troca automática da categoria
  para o jogo aberto.
- Senha opcional no painel (sessões por cookie, freio contra tentativas repetidas).
- Microfone: teste experimental e protegido (não mistura na live ainda).

## 1.1.0 — 2026-12-15

Igual à 1.1.0-rc3, validada no console: gravação local no SSD interno durante a live na Twitch
(1080p60) e troca automática tela do sistema ↔ jogo. O encerramento após o repouso ainda não
foi exercitado no console.

## 1.1.0-rc3 — 2026-12-15

- Corrigido: "Salvar" não fazia nada com a gravação ligada. O campo de espaço livre mínimo
  (dentro de "Avançado", fechado) só aceitava múltiplos de 100 e o padrão é 2048, então o
  navegador bloqueava o envio sem mostrar aviso. O formulário não usa mais essa validação
  silenciosa (o payload valida e responde com a mensagem).

## 1.1.0-rc2 — 2026-12-15

- Lista de discos mostra só destinos reais: SSD interno (`/data`), SSD M.2 (`/mnt/ext1`),
  armazenamento estendido USB (`/mnt/ext0`) e USB (`/mnt/usb0` a `/mnt/usb7`), com nomes amigáveis.
  Antes, dezenas de montagens internas do sistema ocupavam a lista e escondiam esses discos.
- Espaço livre medido com `statfs` (o mesmo que a lista usa); um valor desconhecido não para mais a gravação.

## 1.1.0-rc1 — 2026-12-15

- **Tela do sistema sem jogo:** no modo "só o jogo", a captura troca sozinha para a tela inteira
  enquanto nenhum jogo estiver aberto (antes os espectadores viam tela preta) e volta ao abrir um jogo.
- **Gravação local (VOD):** arquivos `.flv` na pasta escolhida no painel, com lista dos discos
  montados (SSD interno, M.2, USB) e espaço livre; divisão a cada 3,8 GB, parada automática com
  pouco espaço; independente da rede.
- **Modo de repouso:** ao perceber que o console ficou suspenso, a live é encerrada e o PS5 avisa;
  captura indisponível por mais de 1 minuto também encerra a live.

## 1.0.0 — 2026-12-15

Primeira versão estável: igual à 1.0.0-rc2, validada no console (FW 13.60) em lives reais na
Twitch a 1080p60 por RTMPS, com trocas de jogo recuperadas sozinhas e detecção do jogo.

## 1.0.0-rc2 — 2026-12-15

- **Removido o atalho no controle.** Abrir o controle pela biblioteca do sistema (`scePadInit`)
  congelava o payload inteiro (live, painel e log) e deixava o processo impossível de encerrar
  sem reiniciar o console. A live continua controlada pelo painel e pelo início automático ao
  abrir um jogo.
- A cópia anterior do payload é reconhecida por um marcador em memória (pids reaproveitados
  depois de reiniciar não confundem mais) e a verificação tem prazo: uma cópia presa no sistema
  não impede a nova de rodar.
- Os 5 últimos logs são guardados (`.prev` até `.prev5`).

## 1.0.0-rc1 — 2026-12-15

Primeira versão candidata.

- Painel web redesenhado: status ao vivo com cronômetro, gráfico de bitrate, jogo em execução,
  botão único iniciar/parar, título da aba "● AO VIVO", encerrar o payload pelo painel.
- Atalho no controle (removido na rc2).
- Iniciar a live automaticamente quando um jogo abrir.
- Bitrate adaptativo: reduz com a rede congestionada e volta quando estabiliza.
- Troca de jogo mais rápida (~1 s) e sem notificação a cada troca.
- Detecção do jogo em execução (nome e title id).

## 0.3.x — Twitch

- RTMPS pela LibreSSL do sistema, certificado verificado contra as raízes da Twitch.
- Chave criptografada no console; painel web; payload residente; porta 8100; processo `twitchjb.elf`.
- A captura é reaberta sozinha ao abrir/fechar jogos, sem derrubar a conexão.
- Log da execução anterior preservado; registro de crash.

## 0.2.0 — RTMP

- FLV + cliente RTMP próprios; AAC por hardware; silêncio sem jogo; reconexão automática.

## 0.1.0 — Captura

- Captura isolada de H.264 e áudio para arquivo; descobertas da Fase 1 em `docs/fase1-resultados.md`.
