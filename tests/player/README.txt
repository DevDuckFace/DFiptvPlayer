PluginCheck - testa a lista branca de plugins (vlc/plugins.txt):
  - EMBUTIDO: o video fica dentro da janela do app (set_hwnd) e nao abre
    janela de topo "VLC". Falha se houver janela de topo com "VLC".
  - formatos e protocolos: ts, mkv, avi, mpg, mp4, mp3, aac, HLS, DASH,
    HTTP-MP4 (obrigatorios); RTSP e RTMP so informam.

1) Midias locais (uma vez), na pasta MIDIAS, com o ffmpeg que voce tiver:
   sample.mp4 (H.264+AAC), sample.ts (MPEG-TS), sample.mkv, sample.avi
   (MPEG-4 + MP3), sample.mpg (MPEG-2 + MP2), sample.mp3, sample.aac (ADTS).
   Ex.: ffmpeg -f lavfi -i testsrc=size=640x360:rate=25 -f lavfi -i sine -t 8 -c:v libx264 -c:a aac -pix_fmt yuv420p sample.mp4

2) Compilar (Developer Command Prompt; SDK em build\_deps\vlc-src\sdk):
   cl /std:c++20 /EHsc /utf-8 /I <sdk>\include tests\player\PluginCheck.cpp /link <sdk>\lib\libvlc.lib user32.lib

3) Rodar com libvlc.dll e plugins\ ao lado do PluginCheck.exe (como na instalacao):
   PluginCheck.exe <pasta MIDIAS> <pasta SAIDA>
   Exit code 0 = aprovado. Miniaturas PNG vao para a pasta de saida.

SoundCheck - confere se sai som de verdade (ver o topo do .cpp). Rode sempre que
mexer em vlc/plugins.txt: o PluginCheck nao percebe audio mudo.
   Compila junto com o PlayerSmoke (CMakeLists.txt desta pasta). Mudo = codigo de saida 1.
   Amostras: tom de 1 kHz baixo (amplitude 0,03) em MP3, AAC, AC-3 e DTS, a 22,05, 44,1 e
   48 kHz, mono, estereo e 5.1. Um VLC completo gera cada uma:
     vlc -I dummy --play-and-exit tom.wav --sout "#transcode{acodec=mp3,ab=96,channels=2,samplerate=44100}:std{access=file,mux=raw,dst='tom.mp3'}"
   (acodec: mp3, mp4a, a52, dts; mux=ts fora do MP3; DTS pede --sout-avcodec-strict=-2)
   --modulos compara os modulos usados com os do pacote completo do VLC.
   SoundCheck.exe MIDIAS\*.* (um caminho por arquivo)

PlayerSmoke - travamento, audio, qualidade, quedas e miniaturas da camada de player.
Tem CMakeLists.txt proprio; os modos estao no topo de PlayerSmoke.cpp.

tls12_server.js - servidor HTTPS local que provoca a queda do VLC com TLS False Start.
Serve para saber se uma versao nova do VLC ainda precisa do contorno. Uso no topo do arquivo.
