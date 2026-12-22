#include "https.h"
#include "tls_proxy.h"
#include "app.h"
#include <Preferences.h>
#include <lwip/sockets.h>

// One connection (16 KB) + task stack, and some left for Wi-Fi
#define TLS_MIN_FREE  38000
#define TLS_MIN_BLOCK 20000
#define TLS_STACK     7168
#define TLS_IDLE_EXIT 20000

static TlsIdentity *ident = nullptr;
static int listenFd = -1;
static volatile bool running = false;

static bool loadIdentity() {
  if (ident) return true;
  ident = new TlsIdentity();
  Preferences p;
  p.begin("tls", false);
  ident->certLen = p.getBytesLength("cert") ? p.getBytes("cert", ident->cert, sizeof(ident->cert)) : 0;
  bool ok = p.getBytesLength("key") == sizeof(ident->key) && p.getBytes("key", ident->key, sizeof(ident->key)) && ident->certLen;
  if (!ok && tlsMakeIdentity(*ident)) {        // first start: every device gets its own key
    p.putBytes("cert", ident->cert, ident->certLen);
    p.putBytes("key", ident->key, sizeof(ident->key));
    ok = true;
    Serial.println("[HTTPS] certificate created");
  }
  p.end();
  if (!ok) { delete ident; ident = nullptr; Serial.println("[HTTPS] could not create the certificate"); }
  return ok;
}

static void tlsTask(void *) {
  int e = tlsServe(listenFd, 80, *ident, TLS_IDLE_EXIT);
  if (e) Serial.printf("[HTTPS] out of memory, free heap %u\n", (unsigned)ESP.getFreeHeap());
  else Serial.printf("[HTTPS] idle, stack left %u\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  running = false;
  vTaskDelete(nullptr);
}

void httpsBegin() { loadIdentity(); }

bool httpsActive() { return running; }
bool httpsReady() {
  return ident && (running || (ESP.getFreeHeap() >= TLS_MIN_FREE && ESP.getMaxAllocHeap() >= TLS_MIN_BLOCK));
}

void httpsLoop() {
  if (running || !ident) return;
  if (listenFd < 0) {
    static uint32_t lastTry = 0;
    if (lastTry && millis() - lastTry < 2000) return;
    lastTry = millis();
    listenFd = tlsListen(443);
    if (listenFd < 0) return;
  }
  if (!tlsPending(listenFd, 0)) return;
  if (httpsReady()) {
    running = true;
    if (xTaskCreate(tlsTask, "https", TLS_STACK, nullptr, 1, nullptr) == pdPASS) return;
    running = false;
  }
  int fd = accept(listenFd, nullptr, nullptr);  // refuse, so the browser doesn't hang
  if (fd >= 0) close(fd);
  Serial.printf("[HTTPS] not enough memory (free %u)\n", (unsigned)ESP.getFreeHeap());
  appToast("Memory low: no phone GPS", 0xF8A0, 4000);
}
