# DFiptvPlayer


https://github.com/user-attachments/assets/80c24cf9-6bfd-4a51-bd48-2ecaa59c9925


Player IPTV para Windows (cópia/evolução do DFTwitchStream). Carrega várias
playlists M3U/M3U8 (TV ou rádio), navega por categorias (`group-title`), abre
vários canais ao mesmo tempo e mantém uma aba de Favoritos.

**Status:** esqueleto. A janela abre com a tela vazia; as camadas estão em
stub. Veja [ARQUITETURA.md](ARQUITETURA.md).

## Como compilar

Requer Visual Studio 2022 (C++), CMake 3.21+ e Ninja, com acesso à internet
na primeira configuração (baixa GLFW, Dear ImGui, nlohmann/json e libVLC).

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
.\build\bin\DFiptvPlayer.exe
```
