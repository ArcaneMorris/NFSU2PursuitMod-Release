@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
cd /d "%~dp0"
cl /nologo /O2 /EHsc /std:c++17 /D_CRT_SECURE_NO_WARNINGS speechdump.cpp ..\..\src\mtalk.cpp /Fe:speechdump.exe /Fo%TEMP%\ || exit /b 1
