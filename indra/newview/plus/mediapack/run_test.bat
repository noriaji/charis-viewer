@echo off
rem Builds and runs mediapack_test.cpp (the checks of the media pack) on its own. Needs MSVC 2022.
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
set OUT=%TEMP%\mediapack_test_build
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /std:c++17 /utf-8 /W3 /O2 /D_CRT_SECURE_NO_WARNINGS /Fo"%OUT%\\" /Fe"%OUT%\mediapack_test.exe" "%~dp0mediapack_test.cpp" || exit /b 1
"%OUT%\mediapack_test.exe"
endlocal
