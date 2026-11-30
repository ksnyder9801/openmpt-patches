@echo off
setlocal
pushd "%~dp0..\.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist bin\bridge-worker-tests mkdir bin\bridge-worker-tests
cl /nologo /std:c++20 /EHsc /O2 /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE /DMPT_PROJECT_NAMESPACE=OpenMPT /DMPT_BUILD_MSVC /Zc:preprocessor /I src /I common /I mptrack/plugins test/standalone/BridgeWorkerTests.cpp /Fo:bin/bridge-worker-tests/BridgeWorkerTests.obj /Fe:bin/bridge-worker-tests/BridgeWorkerTests.exe /link user32.lib
if errorlevel 1 exit /b 1
bin\bridge-worker-tests\BridgeWorkerTests.exe
set testResult=%errorlevel%
popd
exit /b %testResult%
