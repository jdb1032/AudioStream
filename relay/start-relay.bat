@echo off
title AudioStream Relay
echo.
echo  AudioStream Relay Server
echo  ========================
echo  Keep this window open while streaming.
echo  Close it to stop the relay.
echo.

node relay.js

echo.
echo  Relay stopped. Press any key to close.
pause > nul
