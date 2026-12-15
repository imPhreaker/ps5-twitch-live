# Changelog

## 1.0.0-rc1 — 2026-12-15

Primeira versão candidata.

- Painel web redesenhado: status ao vivo com cronômetro, gráfico de bitrate, jogo em execução,
  botão único iniciar/parar, título da aba "● AO VIVO", encerrar o payload pelo painel.
- Atalho no controle configurável (combinação de botões + tempo segurando) para iniciar/parar.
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
