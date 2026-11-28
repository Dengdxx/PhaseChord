@echo off
rem 无控制台的 CI 也经同一 UTF-8 入口执行。
python "%~dp0msvc-env.py" %*
exit /b %errorlevel%
