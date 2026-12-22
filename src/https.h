#pragma once
// https://<device>/ : the same page and API as http, needed so the phone's
// browser may read its GPS. Runs only while a browser uses it.
void httpsBegin();
void httpsLoop();          // call from loop(), starts the TLS task when a browser connects
bool httpsActive();        // the TLS task is running (it holds about 23 KB of RAM)
bool httpsReady();         // running, or enough memory to start
