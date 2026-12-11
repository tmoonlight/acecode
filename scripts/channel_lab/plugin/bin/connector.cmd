@echo off
rem ACECode channel connector launcher for Windows.
rem Runs plugin\connector.py in the foreground and returns its exit code; prints nothing itself.
rem No labels or goto: cmd misses labels in some line-ending layouts.
setlocal
set "CONNECTOR=%~dp0..\connector.py"
where py >nul 2>nul && (py -3 "%CONNECTOR%" %* & exit /b)
where python >nul 2>nul && (python "%CONNECTOR%" %* & exit /b)
echo {"event":"status","params":{"state":"failed","detail":"\u627e\u4e0d\u5230 Python 3,\u8bf7\u5148\u5b89\u88c5 Python 3.8 \u6216\u66f4\u65b0\u7684\u7248\u672c,\u518d\u91cd\u65b0\u8fde\u63a5"}}
exit /b 1
