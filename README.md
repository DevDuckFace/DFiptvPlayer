# DFiptvPlayer


https://github.com/user-attachments/assets/b3558d74-ada2-4db3-8576-bf85576f1ebd


Player IPTV para Windows 10 e 11 (64 bits). Versão 1.5.1.

- **Playlists:** várias listas M3U/M3U8, por endereço ou arquivo, de TV ou rádio, separadas por categoria.
- **Vários canais ao mesmo tempo**, lado a lado, com miniaturas e favoritos. O selecionado tem contorno vermelho e é o que tem som.
- **Uma barra só, embaixo dos vídeos:** volume, mudo, recarregar, tela cheia e fechar. O volume vale para todos os
  canais e fica guardado. Em tela cheia a barra aparece quando o mouse se mexe.
- **Checar playlist:** testa os canais e tira da lista os que estão fora do ar. Quem voltar ao ar volta
  para a lista na próxima checagem. Se a internet cair durante a checagem, nada é tirado.
- **Nove idiomas:** português, inglês, espanhol, francês, alemão, italiano, turco, russo e chinês.
  Troque em Config. O instalador fala português e inglês.
- **VLC incluído:** o vídeo usa a libVLC 3.0.24, instalada junto. A versão é fixa e só muda com uma versão
  nova do programa.

O programa não traz canais: você usa as suas próprias listas.

## Instalar

Rode `DFiptvPlayer-1.5.1-setup.exe`. Não pede administrador, mas precisa de internet: ele baixa o VLC
(cerca de 83 MB) do site oficial e confere o arquivo antes de usar. Instalar por cima de uma versão
anterior mantém playlists, favoritos e configurações, que ficam em `%LOCALAPPDATA%\DFiptvPlayer`.

## Compilar

Requer Visual Studio 2022 ou mais novo (C++), CMake 3.21+ e Ninja, com internet na primeira vez.

```powershell
.\build.bat
```

O script compila, roda os testes e gera o instalador em `dist\`. Detalhes técnicos em `ARQUITETURA.md`,
na pasta do projeto.

## Licenças

O código do app segue o arquivo `LICENSE`. A libVLC é da VideoLAN (LGPL 2.1 ou posterior), com os
arquivos oficiais, sem alteração: https://www.videolan.org/vlc/. Só na memória, ao abrir, o app ajusta
três ponteiros internos da `libvlccore.dll` para gastar menos CPU (`src/player/VlcWaitFix.cpp`).
