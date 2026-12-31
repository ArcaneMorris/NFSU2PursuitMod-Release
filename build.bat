@echo off
rem Builds NFSU2Pursuit.asi (32-bit) with Visual Studio 2022 and copies it into the game's scripts folder.
setlocal
set VS=C:\Program Files\Microsoft Visual Studio\2022\Community
call "%VS%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
rem The version in the log: the root VERSION file and the short git commit (unknown without git)
set MODVER=dev
if exist VERSION set /p MODVER=<VERSION
set MODCOMMIT=unknown
for /f %%c in ('git rev-parse --short HEAD 2^>nul') do set MODCOMMIT=%%c
cl /nologo /O2 /MT /EHsc /std:c++17 /W3 /GS- /DNDEBUG /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DMOD_VERSION=\"%MODVER%\" /DMOD_COMMIT=\"%MODCOMMIT%\" ^
   src\dllmain.cpp src\pursuit.cpp src\overlay.cpp src\siren.cpp src\config.cpp src\autotest.cpp src\music.cpp src\roads.cpp src\wroad.cpp src\wroadnav.cpp src\wroadpath.cpp src\wwalls.cpp src\watch.cpp src\mwfe.cpp src\mwhud.cpp src\customhud.cpp src\uitextures.cpp src\mtalk.cpp src\chatter.cpp src\speechseq.cpp src\nativespeech.cpp src\speedbreaker.cpp src\breakerpieces.cpp src\rbprops.cpp src\collisionaudio.cpp src\mwfx.cpp src\mwmix.cpp src\carpool.cpp src\bgtest.cpp src\lightbar.cpp src\copengine.cpp src\worldray.cpp src\arrest.cpp src\pursuitcam.cpp src\introaudio.cpp src\arrestaudio.cpp src\radaraudio.cpp src\rewardaudio.cpp src\testsession.cpp src\u2hud.cpp src\copdamage.cpp src\mwchassis.cpp src\photomode.cpp src\visualtreatment.cpp ^
   /Fobuild\ /Fe:build\NFSU2Pursuit.asi /LD /link /DLL /SAFESEH:NO /MAP:build\NFSU2Pursuit.map user32.lib winmm.lib advapi32.lib ole32.lib windowscodecs.lib || exit /b 1
if /i "%1"=="noinstall" exit /b 0
copy /y build\NFSU2Pursuit.asi "..\Need for Speed - Underground 2\scripts\" >nul && echo Installed to Need for Speed - Underground 2\scripts
rem Housekeeping: delete old test leftovers (test career copies, raw test shots, old logs; see tools\cleanup.py).
python tools\cleanup.py 2>nul
