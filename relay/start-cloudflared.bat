@echo off
title AudioStream - Cloudflare Tunnel
echo.
echo  AudioStream - Cloudflare Tunnel
echo  =================================
echo  Make sure the relay is already running (start-relay.bat).
echo  Copy the https://...trycloudflare.com URL shown below,
echo  then enter it in the plugin as:  wss://...trycloudflare.com
echo.

cloudflared-windows-amd64.exe tunnel --url http://localhost:9000

echo.
echo  Tunnel stopped. Press any key to close.
pause > nul
