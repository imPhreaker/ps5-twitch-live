# Fase 2 — resultados no PS5 (14/12/2026)

PS5 FW 13.60 enviando para um MediaMTX (Windows, `mediamtx.exe`) na mesma rede local.
O teste 3 (720p60, 4500 kbps, 90 s, jogo em movimento) rodou o build `0be80da`.

## Teste 2 (jogo pausado no menu)
- O vídeo ficou entre 200 e 500 kbps. Era o menu de pausa: o encoder gasta pouco com imagem parada.
- As duas quedas foram o `mediamtx.exe` sendo fechado. Na primeira, a volta levou ~8 s.
- O teto de 30 s entre tentativas de reconexão era longo demais; baixou para 10 s (`eee2208`).

## Teste 3 (jogando)
- `dump.flv` (30 s): **zero erros de decodificação**.
  - Vídeo a 59,94 fps; o maior intervalo entre quadros é de 17 ms (nenhum quadro perdido).
  - Áudio com 46,876 pacotes/s (o esperado é 46,875): sem deriva entre áudio e vídeo.
  - Keyframes a cada 2,01–2,02 s (15 em 30 s).
  - Vídeo entre 1,7 e 4,5 Mbps por segundo, com média de ~3,6 Mbps (alvo 4,5); o encoder fica um
    pouco abaixo do alvo em cenas mais leves. Áudio AAC de hardware a 128 kbps exatos.
  - Imagem do jogo conferida: nítida e com as cores corretas.
- Reconexão: o servidor foi fechado aos 50,3 s e o stream voltou aos 55,9 s, recomeçando num keyframe.
- O payload parou sozinho aos 90 s e encerrou tudo de forma limpa.
- Avaliação do usuário, assistindo: "parece tudo ok e a qualidade parece boa".

## Ponto de atenção: vazão
- Entre 60 e 66 s o envio caiu para ~1,6 Mbps enquanto o encoder produzia 4,2 Mbps. A fila
  passou de 4 s e foi descartada (~4 s de vídeo pulados para quem assiste).
- Isso aconteceu logo depois da reconexão. A causa pode ser o servidor ou o player reabrindo, ou o
  Wi-Fi do PS5. Na Twitch, o upload da internet e a estabilidade da rede vão pesar.
