@echo off
rem Headless Ghidra analysis of Underground 2's SPEED2.EXE; decompiles every function to u2_speed2_decomp.c.
setlocal
set JAVA_HOME=%USERPROFILE%\Tools\jdk-21.0.12.1+1
set GHIDRA=%USERPROFILE%\Tools\ghidra_12.1.4_PUBLIC
set HERE=%~dp0
set EXE=%HERE%..\..\..\Need for Speed - Underground 2\SPEED2.EXE
if not exist %USERPROFILE%\Tools\ghidra_projects mkdir %USERPROFILE%\Tools\ghidra_projects
call "%GHIDRA%\support\analyzeHeadless.bat" %USERPROFILE%\Tools\ghidra_projects U2_speed2 -import "%EXE%" -overwrite -max-cpu 2 -analysisTimeoutPerFile 14400 -scriptPath "%HERE%." -postScript ExportDecomp.java "%HERE%u2_speed2_decomp.c" > "%HERE%u2_headless.log" 2>&1
echo exit %ERRORLEVEL% >> "%HERE%u2_headless.log"
