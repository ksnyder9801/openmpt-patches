@echo off
setlocal
pushd "%~dp0..\.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist bin\output-position-tests mkdir bin\output-position-tests
cl /nologo /std:c++20 /EHsc /O2 /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE /DMPT_PROJECT_NAMESPACE=OpenMPT /DMPT_BUILD_MSVC /Zc:preprocessor /I src /I common /I mptrack/plugins test/standalone/OutputPositionTests.cpp /Fo:bin/output-position-tests/OutputPositionTests.obj /Fe:bin/output-position-tests/OutputPositionTests.exe
if errorlevel 1 exit /b 1
bin\output-position-tests\OutputPositionTests.exe
set testResult=%errorlevel%
popd
exit /b %testResult%
