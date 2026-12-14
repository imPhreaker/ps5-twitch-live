# Fase 0 — resumo do estudo do ps5-discord-ng

Base estudada: `upstream/` = geodox/ps5-discord-ng @ `b1f8030` (v26.12.14, 1.0), MIT.

## 1. Como a captura é inicializada (`stream/stream_avcap.c`)

**Carga global (`stream_avcap_global_init`, 1x por processo):**
- `sceKernelLoadStartModule` em `libSceLibcInternal`, `libSceIpmi`, `libSceAvSetting`,
  `libSceResourceArbitrator` e `libSceAvcap2.sprx`.
- Resolve por NID (`kernel_dynlib_resolve`) 17 funções do Avcap2: `Initialize`, `Terminate`,
  `GetSupportInformation`, `GetVideoOutMode`, `QueryVideoEncoderMemorySize`,
  `AllocateVideoEncoderMemory`, `FreeEncoderVideoMemory`, `OpenVideo`, `OpenAudio`, `Start`,
  `Stop`, `Close`, `GetNonVclNalUnitStream(2)`, `ReadVideo`, `ReadAudio`, `RequestKeyFrame`;
  e 4 do ResourceArbitrator (slot, ChangeState, SetCallback, IsExecutable).
- Detecta FW ≥ 13.40 (`is_1360`): desloca +8 bytes vários campos da struct de OpenVideo.

**Abertura (`stream_avcap_open`), caminho normal ≤ 1080p (perfil 5 = ShareScreen):**
1. `Initialize` → `GetVideoOutMode(&vout_mode)`.
2. ResourceArbitrator `ChangeState(165 = SCREEN_SHARE, "RUNNING", pid)`.
3. `GetNonVclNalUnitStream2(req)` → SPS em `out+0x18` (len `+0x10`), PPS em `out+0xa0` (len `+0x98`), Annex-B.
4. `QueryVideoEncoderMemorySize` → `AllocateVideoEncoderMemory`.
5. `OpenVideo(blk 0x300)` → `Start` → `RequestKeyFrame`.
6. `OpenAudio` (ver abaixo).

**Parâmetros conhecidos do bloco `OpenVideo`** (tudo engenharia reversa; o resto do bloco é opaco):

| Offset | Valor | Significado (segundo o código/comentários) |
|---|---|---|
| `0x14` | 5 / 2 | perfil: 5 = ShareScreen, 2 = Remote Play (1440p/4K) |
| `0x18` | 3/4/5/6 | resolução: 720p / 1080p / 1440p / 2160p |
| `0x1c` | 0/1 | 30 fps / 60 fps |
| `0x24` | 0 | codec H.264 |
| `0xc8`, `0xcc` | bitrate | dois campos iguais (provavelmente alvo e máximo → ~CBR) |
| `0xd0` | bitrate·1001/(fps·1000) | bytes por quadro |
| `0xd4` | `0x23` (35) | **desconhecido** (QP? GOP?) — suposição |
| `0xd8` | `0x33` | desconhecido |
| `0x10c` | per_frame>>3 | desconhecido (buffer?) |
| `0x2a4+δ` | 1/5/7 (+1) | fonte: só jogo, ou +1 = tela inteira (Home incluída) |

**Áudio:** `OpenAudio(ap 0x38)` no perfil 5 com `format` em `ap+0x18`: **0 = PCM float32 48 kHz
estéreo**, **2 = Opus do sistema** (bitrate em `ap+0x28`). Formato 1 não aparece no código.
No Home sem jogo, `OpenAudio` devolve `0x81950008` (busy) até um jogo rodar.

**Leitura:** `ReadVideo(vh, buf, 0x17e800, info[0x70], 0)` é bloqueante, devolve 1 quadro Annex-B;
`0x8195000e` = tela protegida (privacy guard), pulado. O original prefixa SPS/PPS antes de cada IDR.
`info+0x00` é copiado como `pts_us`, **mas o original não o usa**: o RTP usa o relógio de parede
(`now_ms`). O flag de keyframe em `info+0x14` é declarado não confiável; detecta IDR olhando o NAL 5.

**Keyframes/GOP:** não há parâmetro de GOP identificado. Existe `RequestKeyFrame(vh)` (comprovado).
No caminho Remote Play o original pede IDR a cada 60/120 quadros (2 s) porque esse perfil "só emite
o IDR inicial"; no ShareScreen depende de RTCP PLI/FIR. O intervalo natural de IDR do perfil 5 é
**desconhecido** — medir na Fase 1.

## 2. Como o processo fica residente (`src/main.c`)
- O `elfldr` executa o ELF como processo próprio; `main()` nunca retorna enquanto ativo (loop watcher).
- Instância única: `/data/discord-ng/pid` guarda `pid addr marker0 marker1`; uma cópia nova lê o
  marcador da antiga via `mdbg_copyout`, cria o arquivo `stop` e, se não sair em 8 s, `SIGKILL`.
- Ordem: `kmem_lock_enable` → mkdir dados → substituir instância anterior → log → checa FW →
  `libressl_init` → vault → hooks ShellUI/Party → `stream_avcap_global_init` → thread HTTP :8099 → watcher.
- A captura roda no próprio processo do payload; não precisa de hooks nem de troca de authid
  (o authid só é elevado no helper de ptrace, que não usaremos).

## 3. TLS: há duas pilhas
- `src/libressl_dyn.c`: carrega a **LibreSSL do sistema** (`libSceLibreSsl3.sprx`) por ponteiros
  (TLS client, AES-GCM, SHA-256, RAND). Custo zero em tamanho. Usada pelo vault e login.
- `stream_ws.c`: **BoringSSL estática** (só para o WebSocket do Discord, `SSL_VERIFY_NONE`).
- Para RTMPS dá para usar só a LibreSSL do sistema → **sem BoringSSL, sem libdave/mlspp/opus**.

## 4. Build
- `src/build_payload.sh`: precisa de `$PS5_PAYLOAD_SDK` (padrão `~/ps5-payload-sdk`), `prospero-clang`,
  `ld.lld`, e de um prefixo `~/dave-ps5-test/prefix` com libdave, mlspp, BoringSSL, nlohmann_json e
  libopus, gerado por `probes/build_dave_test.sh` (clona e compila tudo com `prospero-cmake`).
- Também roda `caves/build_caves.sh` (gera `src/caves_embed.h`) e `web/embed.sh` (gera `src/web_*.h`).
- SDK: ps5-payload-sdk v0.50 (19/11/2026), binário em zip; requer `clang-18`, `lld-18`, `wget`
  (Debian/Ubuntu). **Licença do SDK: GPLv3+** (exceto headers FreeBSD).
- `probes/avcap2_probe.c` + `build_probe.sh`: probe isolado que já grava `.h264` + `.pcm` —
  ponto de partida natural da Fase 1.

### Ambiente montado (Docker, 14/12/2026)
- Imagem `ps5-payload-build:v0.50` (`build-env/Dockerfile`): Ubuntu 24.04 + **clang-20/lld-20** + SDK v0.50.
- **clang-18 não serve para o original:** o `discord_cave` sai com 7199 B e estoura o
  `_Static_assert(<= 6144)` em `main.c:1634`. Com clang-20 fica com 5774 B.
- Dependências DAVE em cache no volume Docker `ps5-dave-cache` (BoringSSL/mlspp/libdave sem versão
  fixa, clonados do HEAD em 14/12/2026; opus v1.5.2).
- `bash build-env/build-upstream.sh [deps]` → `upstream/out/ps5-discord-ng.elf` =
  **6.763.984 bytes**, sha256 `7edb3a8c…ebf710`. Únicos avisos: `ld.lld: cannot find entry symbol _start`
  dos caves (esperado). Árvore do `upstream/` continua limpa.
- Probe isolado (`probes/build_probe.sh`) também compila: `avcap2-probe.elf` = 112.152 bytes.

## 5. Twitch (conferido em help.twitch.tv/s/article/broadcasting-guidelines, 14/12/2026)
- Vídeo: H.264, **CBR**, **keyframe a cada 2 s**, perfil Main/High.
- 1080p60 = 6000 kbps · 1080p30 = 4500 · 720p60 = 4500 · 720p30 = 3000.
- Áudio: **AAC-LC**, estéreo ou mono, recomendado 96 kbps, **máximo 160 kbps**, qualquer taxa.
- A página **não** declara um teto rígido de bitrate; 6000 kbps é o maior recomendado.
- Ingest (ingest.twitch.tv/ingests): `rtmps://<host>/app/{stream_key}`, p. ex.
  `ingest.global-contribute.live-video.net`. Porta não declarada (padrão RTMPS = 443).
