@echo off
echo ===========================================
echo Gerando Instalador do Braga Link OBS Plugin
echo ===========================================

cd /d "%~dp0"

if not exist "build" (
    mkdir build
)
cd build

echo Configuracao do CMake com Visual Studio 2026...
cmake -G "Visual Studio 18 2026" -A x64 ..

if %ERRORLEVEL% NEQ 0 (
    echo Erro ao configurar o CMake. Certifique-se de que o SDK do OBS e o Qt6 estao configurados.
    pause
    exit /b %ERRORLEVEL%
)

echo Compilando o Plugin...
cmake --build . --config Release

if %ERRORLEVEL% NEQ 0 (
    echo Erro durante a compilacao.
    pause
    exit /b %ERRORLEVEL%
)

echo Gerando Instalador (NSIS / ZIP)...
cpack -G "NSIS;ZIP" -C Release

if %ERRORLEVEL% NEQ 0 (
    echo Erro ao gerar o instalador com CPack.
    pause
    exit /b %ERRORLEVEL%
)

echo ===========================================
echo Instalador gerado com sucesso na pasta build!
echo ===========================================
pause
