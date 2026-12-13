// Wi-Fi station, mDNS name and the HTTP web app / JSON API.
#pragma once

#define HUB_HOSTNAME "lights" // http://lights.local/

void web_start();          // Starts Wi-Fi if credentials are saved; never blocks the Matter stack.
void web_status();         // Logs Wi-Fi state and the app URL.
void web_restart_soon();   // Reboots after the console reply is printed.
