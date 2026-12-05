@echo off
setlocal

set "GCC_BIN=E:\Lib\mingw64\bin"
set "SFML_DIR=E:\Lib\SFML-3.1.0"
set "BUILD_DIR=%~dp0..\build"
set "PATH=%GCC_BIN%;%SFML_DIR%\bin;%PATH%"

if not exist "%BUILD_DIR%\." mkdir "%BUILD_DIR%"
if not exist "%BUILD_DIR%\." exit /b 1

set "APP=%BUILD_DIR%\%~n1.exe"
"%GCC_BIN%\g++.exe" -std=c++17 -g -Wall -Wextra "%~f1" ^
    -I"%SFML_DIR%\include" -L"%SFML_DIR%\lib" ^
    -o "%APP%" -lsfml-graphics -lsfml-window -lsfml-system
if errorlevel 1 exit /b %errorlevel%

pushd "%~dp1" || exit /b 1

rem Use UTF-8 for the app, then restore the terminal code page.
set "SFML_PREVIOUS_CODE_PAGE="
for /f "tokens=2 delims=:" %%P in ('chcp') do set "SFML_PREVIOUS_CODE_PAGE=%%P"
if defined SFML_PREVIOUS_CODE_PAGE chcp 65001 >nul
"%APP%"
set "APP_EXIT_CODE=%errorlevel%"
if defined SFML_PREVIOUS_CODE_PAGE chcp %SFML_PREVIOUS_CODE_PAGE% >nul

popd
exit /b %APP_EXIT_CODE%
