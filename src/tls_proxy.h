#pragma once
// Small HTTPS front end for the device's own web server.
//
// Phone browsers give a page the phone's position only over https. The Arduino
// WebServer speaks plain http, so this accepts TLS connections and passes each
// request to it on 127.0.0.1. All pages and API calls work the same on both.
// TLS is BearSSL (lib/bearssl): one connection takes about 16 KB, where the ESP32's built-in
// mbedTLS takes 45 KB. Plain BSD sockets, so it also runs on a PC (test/host/tls_proxy_main.cpp).
#include <stddef.h>
#include <stdint.h>

struct TlsIdentity {        // self-signed certificate (DER) + P-256 private key
  uint8_t cert[640]; size_t certLen = 0;
  uint8_t key[32];
};

bool tlsMakeIdentity(TlsIdentity &id);             // new EC P-256 key + certificate
int  tlsListen(uint16_t port);                     // listening socket, or -1
bool tlsPending(int listenFd, int waitMs);         // a browser is waiting to connect

// Serve connections one after another until none arrived for idleExitMs.
// Returns 0, or -1 if there is not enough memory.
int  tlsServe(int listenFd, uint16_t httpPort, const TlsIdentity &id, uint32_t idleExitMs);
