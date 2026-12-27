@echo off
rem Compila e roda os testes de parser, storage e checker, sem CMake.
rem Saida em %TEMP%\dfiptv-tests, para nao disputar a pasta build\ com outros builds.
setlocal
set "ROOT=%~dp0.."
set "OUT=%TEMP%\dfiptv-tests"
rem vcvars64 chama vswhere.exe: a pasta do Installer no PATH evita a mensagem de erro.
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
rem Ajuste VCVARS se o VS estiver em outro lugar (ou rode de um Developer Prompt).
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if exist "%VCVARS%" call "%VCVARS%" >nul
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%OUT%"
set "LIBS=winhttp.lib shell32.lib ole32.lib oleaut32.lib shlwapi.lib user32.lib advapi32.lib ws2_32.lib psapi.lib"
set "OBJS=M3uParser.obj Storage.obj ChannelChecker.obj Util.obj Log.obj Http.obj"
cl /nologo /c /MP /O2 /std:c++20 /EHsc /utf-8 /W3 /D UNICODE /D _UNICODE /D NOMINMAX /D WIN32_LEAN_AND_MEAN /D _CRT_SECURE_NO_WARNINGS ^
   /I "%ROOT%\src" /I "%ROOT%\build\_deps\nlohmann_json-src\include" ^
   "%~dp0test_parser_storage.cpp" "%~dp0test_checker.cpp" "%~dp0check_playlist.cpp" ^
   "%ROOT%\src\parser\M3uParser.cpp" "%ROOT%\src\storage\Storage.cpp" "%ROOT%\src\checker\ChannelChecker.cpp" ^
   "%ROOT%\src\core\Util.cpp" "%ROOT%\src\core\Log.cpp" "%ROOT%\src\core\Http.cpp"
if errorlevel 1 (echo BUILD FALHOU & exit /b 1)
for %%T in (test_parser_storage test_checker check_playlist) do (
  link /nologo /OUT:%%T.exe %%T.obj %OBJS% %LIBS%
  if errorlevel 1 (echo LINK FALHOU & exit /b 1)
)
rem Traducoes: todas as chaves nos nove idiomas e nenhum texto fixo na interface.
cl /nologo /std:c++20 /EHsc /utf-8 /W3 /D UNICODE /D NOMINMAX /D WIN32_LEAN_AND_MEAN /I "%ROOT%\src" ^
   "%~dp0test_i18n.cpp" "%ROOT%\src\core\I18n.cpp" /Fe:test_i18n.exe /link user32.lib
if errorlevel 1 (echo BUILD FALHOU & exit /b 1)
cl /nologo /std:c++20 /EHsc /utf-8 /W4 /D NOMINMAX /I "%ROOT%\src" /I "%~dp0." "%~dp0test_subtitles.cpp" /Fe:test_subtitles.exe
if errorlevel 1 (echo BUILD FALHOU & exit /b 1)
set RC=0
.\test_parser_storage.exe || set RC=1
.\test_checker.exe || set RC=1
.\test_i18n.exe "%ROOT%\src" || set RC=1
.\test_subtitles.exe || set RC=1
exit /b %RC%
