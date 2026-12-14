# Fase 1 — resultados da captura no PS5 (14/12/2026)

Console FW 13.60 (`0x13600007`), build `08370a4`, padrão 1080p60 6 Mbps, 30 s, jogo rodando.
Todos os passos do Avcap2 retornaram 0. Arquivos analisados com ffmpeg no container.

## Vídeo
- 1798 quadros em 30 s = **59,94 fps** (SPS: time_scale 240000 / units_in_tick 2002).
- H.264 **Main (77), nível 5.0**, 1920x1080, yuv420p, `poc_type=2`, `max_num_reorder_frames=0`.
- **Sem B-frames**: 1788 P + 10 I. No FLV, composition time = 0 e DTS = PTS.
- O ffmpeg decodifica o `capture.h264` inteiro **sem nenhum erro**; os quadros conferidos estão corretos.
- O SPS/PPS **não** vem dentro do stream: nossa captura os prefixou nos 10 IDRs.
- Bitrate ~6 Mbps quando há movimento (5,9–6,1 Mbps por janela de 5 s); 239 kbps nos 5 s iniciais (cena quase estática).

## Keyframes
- **Sem pedido, o encoder não gera nenhum IDR** (só os 2 iniciais, nos quadros 0 e 1; depois 15 s só de P).
- Com `RequestKeyFrame` a cada 2 s: IDRs a cada **2002 ms / 120 quadros** (um intervalo de 1985 ms).
- Latência entre o pedido e o IDR: 24–33 ms (1–2 quadros).
- **Conclusão:** o keyframe de 2 s é responsabilidade do payload, que chama `RequestKeyFrame` a cada 2 s.

## Bloco de info do `ReadVideo` (0x70 bytes)
O original lê `info+0x00` como `pts_us`, **mas isso está errado**: `+0x00` é o tamanho da estrutura.

| Offset | Tipo | Valor observado | Significado (dedução) |
|---|---|---|---|
| `0x00` | u64 | `0x70` | tamanho da estrutura |
| `0x08` | u64 | +4004 por quadro | **PTS em ticks de 240 kHz** (4004/240000 = 16,683 ms) |
| `0x10` | u64 | = PTS do quadro anterior | PTS anterior |
| `0x1c` | u32 | 1 em IDR, 3 em P | tipo de quadro |
| `0x20` | u32 | 1, 2, 3… | contador de quadros |
| `0x3c` / `0x40` | u32 | 1920 / 1080 | largura / altura |
| `0x5c` | u32 | = bytes devolvidos | tamanho do quadro |

## Áudio PCM (formato 0)
- 48 kHz confirmados (48034 quadros/s medidos), estéreo float32, blocos de 1024 quadros (8192 B) a cada ~21,3 ms.
- Volume: média −24,3 dB, pico −6,4 dB. O áudio é real, não silêncio.
- `info+0x00` = `0x10` (tamanho); **`info+0x08` = PTS no mesmo relógio de 240 kHz do vídeo** (+5120 por bloco).

## Áudio formato 1 = **AAC-LC por hardware**
- `OpenAudio(format=1, ap+0x1c=165, ap+0x28=128000)` → 0. Os pacotes têm 278–544 B e começam com `0x21`
  (elemento CPE do AAC cru, sem ADTS).
- Envolvidos em ADTS (`tools/fmt1_to_adts.py`), o ffprobe os identifica como **aac LC, 48 kHz, estéreo,
  ~139 kbps**. O ffmpeg decodifica os 20 pacotes **sem erros**, com volume médio −26,8 dB (áudio real).
- 1 pacote = 1024 amostras (PTS +5120 = 21,33 ms), no mesmo relógio de 240 kHz.
- **Conclusão:** não é preciso fdk-aac nem faac. O FLV recebe esses pacotes direto, com o
  AudioSpecificConfig `0x11 0x90` (AAC-LC, 48 kHz, 2 canais).
- **Falta confirmar:** se o campo de bitrate (`ap+0x28`) é respeitado (pedimos 128k e a média de 20
  pacotes deu ~139k) e se o encoder segue estável por minutos.

## Outros
- `GetSupportInformation` → `0x81950001` (erro, buffer zerado). Não é necessário.
- `GetVideoOutMode` → `0x13c` → fonte 1 (só a camada do jogo).
