@echo off
setlocal
pushd "%~dp0..\.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist bin mkdir bin
cl /nologo /EHsc /MD /LD /std:c++17 /D_WIN32_WINNT=0x0601 test\BridgeConcurrencyFixture.cpp /Fe:bin\BridgeConcurrencyFixture.dll /Fo:bin\BridgeConcurrencyFixture.obj user32.lib
if errorlevel 1 exit /b 1
python -B test\bridge_concurrency.py %*
set testResult=%errorlevel%
popd
exit /b %testResult%
