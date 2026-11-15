@echo off
rem Headless Ghidra analysis of Most Wanted's speed.exe; decompiles every function to mw_speed_decomp.c.
setlocal
set JAVA_HOME=%USERPROFILE%\Tools\jdk-21.0.12.1+1
set GHIDRA=%USERPROFILE%\Tools\ghidra_12.1.4_PUBLIC
set HERE=%~dp0
set EXE=%HERE%..\..\..\Need For Speed Most Wanted Black Edition\speed.exe
if not exist %USERPROFILE%\Tools\ghidra_projects mkdir %USERPROFILE%\Tools\ghidra_projects
call "%GHIDRA%\support\analyzeHeadless.bat" %USERPROFILE%\Tools\ghidra_projects MW_speed -import "%EXE%" -overwrite -max-cpu 2 -analysisTimeoutPerFile 14400 -scriptPath "%HERE%." -postScript ExportDecomp.java "%HERE%mw_speed_decomp.c" > "%HERE%mw_headless.log" 2>&1
echo exit %ERRORLEVEL% >> "%HERE%mw_headless.log"
