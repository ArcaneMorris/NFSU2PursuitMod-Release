@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
cd /d "%~dp0"
cl /nologo /O2 /EHsc /std:c++17 /D_CRT_SECURE_NO_WARNINGS /DWIN32_LEAN_AND_MEAN /DNOMINMAX chattertest.cpp ..\..\src\chatter.cpp ..\..\src\mtalk.cpp /Fe:chattertest.exe /Fo%TEMP%\ winmm.lib || exit /b 1
