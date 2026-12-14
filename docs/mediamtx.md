# MediaMTX no homelab (servidor RTMP de teste)

O [MediaMTX](https://github.com/bluenviron/mediamtx) recebe o RTMP do PS5 e deixa assistir
por RTMP, RTSP, HLS ou WebRTC. Sem configuração ele aceita qualquer caminho, sem senha.
Use só na rede local.

## Subir

```bash
docker run -d --name mediamtx --restart unless-stopped \
  -p 1935:1935 -p 8554:8554 -p 8888:8888 -p 8889:8889 -p 8189:8189/udp \
  bluenviron/mediamtx:latest
```

Ou com Compose (`docker-compose.yml`):

```yaml
services:
  mediamtx:
    image: bluenviron/mediamtx:latest
    container_name: mediamtx
    restart: unless-stopped
    ports:
      - "1935:1935"     # RTMP (o PS5 envia para cá)
      - "8554:8554"     # RTSP
      - "8888:8888"     # HLS no navegador
      - "8889:8889"     # WebRTC no navegador
      - "8189:8189/udp" # WebRTC
```

Portas que o PS5 precisa alcançar: **1935/TCP**. Libere no firewall do servidor.

## Configurar o PS5

Crie `/data/ps5-twitch-live/stream.ini` (por FTP), trocando o IP:

```ini
url = rtmp://192.168.0.10:1935/live
key = ps5
preset = 720p60
seconds = 120
dump_flv_s = 20
```

O stream fica no caminho `live/ps5` (`url` + `/` + `key`).

## Assistir

- VLC → Mídia → Abrir fluxo de rede: `rtmp://192.168.0.10:1935/live/ps5`
- Navegador (HLS): `http://192.168.0.10:8888/live/ps5`
- Navegador (WebRTC, menor atraso): `http://192.168.0.10:8889/live/ps5`
- Linha de comando: `ffplay rtmp://192.168.0.10:1935/live/ps5`

## Log do servidor

`docker logs -f mediamtx` deve mostrar:

```
[RTMP] [conn 192.168.0.x:...] is publishing to path 'live/ps5', 2 tracks (H264, MPEG-4 Audio)
```
