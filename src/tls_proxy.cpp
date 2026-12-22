#include "tls_proxy.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#ifdef ARDUINO
#include <Arduino.h>
#include <lwip/sockets.h>
static uint32_t nowMs() { return millis(); }
static void randomBytes(uint8_t *p, size_t n) { esp_fill_random(p, n); }
#else
#include <arpa/inet.h>
#include <sys/random.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
static uint32_t nowMs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
static void randomBytes(uint8_t *p, size_t n) { if (getrandom(p, n, 0) != (ssize_t)n) abort(); }
#endif
#include <bearssl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

static const uint32_t HANDSHAKE_MS = 10000; // whole TLS handshake
static const uint32_t IDLE_MS = 15000;      // open connection without a request
static const uint32_t YIELD_IDLE_MS = 2500; // the same, while another connection waits
static const uint32_t YIELD_BUSY_MS = 4000; // a waiting connection gets its turn after this
static const uint32_t IO_MS = 15000;        // stalled in the middle of a request or response
static const uint32_t UPSTREAM_MS = 40000;  // /api/resolve may take several requests
static const size_t BUF = 1460;
// BearSSL works with buffers smaller than the 16 KB TLS maximum as long as the browser sends
// small records. The page keeps every request under 5 KB (see uploadParts in web/index.html).
static const size_t TLS_IN = 6144 + 325, TLS_OUT = BUF + 85;
static const size_t HEAD_MAX = 2560;        // request head (Chrome sends about 1 KB)

struct Rng {
  mbedtls_entropy_context ent;
  mbedtls_ctr_drbg_context drbg;
  Rng() { mbedtls_entropy_init(&ent); mbedtls_ctr_drbg_init(&drbg); }
  ~Rng() { mbedtls_ctr_drbg_free(&drbg); mbedtls_entropy_free(&ent); }
  int seed() { return mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const uint8_t *)"bikegps", 7); }
};

// ------------------------------------------------------------ certificate
bool tlsMakeIdentity(TlsIdentity &id) {
  Rng rng;
  mbedtls_pk_context pk; mbedtls_pk_init(&pk);
  mbedtls_x509write_cert crt; mbedtls_x509write_crt_init(&crt);
  mbedtls_mpi serial; mbedtls_mpi_init(&serial);
  // subjectAltName DNS:bikegps.local, extendedKeyUsage serverAuth
  static const uint8_t SAN[] = {0x30, 0x0F, 0x82, 0x0D, 'b', 'i', 'k', 'e', 'g', 'p', 's', '.', 'l', 'o', 'c', 'a', 'l'};
  static const uint8_t EKU[] = {0x30, 0x0A, 0x06, 0x08, 0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01};
  static const char NAME[] = "CN=bikegps.local,O=Bike GPS";
  uint8_t sn[8];
  bool ok = false;
  do {
    if (rng.seed()) break;
    if (mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY))) break;
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk), mbedtls_ctr_drbg_random, &rng.drbg)) break;
    if (mbedtls_ctr_drbg_random(&rng.drbg, sn, sizeof(sn))) break;
    sn[0] = (sn[0] & 0x7F) | 0x40;                 // positive, never zero
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &pk);
    mbedtls_x509write_crt_set_issuer_key(&crt, &pk);
    if (mbedtls_mpi_read_binary(&serial, sn, sizeof(sn)) || mbedtls_x509write_crt_set_serial(&crt, &serial)) break;
    if (mbedtls_x509write_crt_set_subject_name(&crt, NAME) || mbedtls_x509write_crt_set_issuer_name(&crt, NAME)) break;
    if (mbedtls_x509write_crt_set_validity(&crt, "20250101000000", "20450101000000")) break;
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1)) break;
    if (mbedtls_x509write_crt_set_extension(&crt, MBEDTLS_OID_SUBJECT_ALT_NAME, MBEDTLS_OID_SIZE(MBEDTLS_OID_SUBJECT_ALT_NAME), 0, SAN, sizeof(SAN))) break;
    if (mbedtls_x509write_crt_set_extension(&crt, MBEDTLS_OID_EXTENDED_KEY_USAGE, MBEDTLS_OID_SIZE(MBEDTLS_OID_EXTENDED_KEY_USAGE), 0, EKU, sizeof(EKU))) break;
    // the DER writers fill the buffer from its end
    int n = mbedtls_x509write_crt_der(&crt, id.cert, sizeof(id.cert), mbedtls_ctr_drbg_random, &rng.drbg);
    if (n <= 0) break;
    memmove(id.cert, id.cert + sizeof(id.cert) - n, n); id.certLen = n;
    if (mbedtls_ecp_write_key(mbedtls_pk_ec(pk), id.key, sizeof(id.key))) break;
    ok = true;
  } while (0);
  mbedtls_mpi_free(&serial);
  mbedtls_x509write_crt_free(&crt);
  mbedtls_pk_free(&pk);
  return ok;
}

// ------------------------------------------------------------ sockets
static bool waitFd(int fd, bool wr, int ms) {
  fd_set s; FD_ZERO(&s); FD_SET(fd, &s);
  timeval tv = {ms / 1000, (ms % 1000) * 1000};
  return select(fd + 1, wr ? nullptr : &s, wr ? &s : nullptr, nullptr, &tv) > 0;
}

static void setNonBlock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

int tlsListen(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  sockaddr_in a = {};
  a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, (sockaddr *)&a, sizeof(a)) || listen(fd, 4)) { close(fd); return -1; }
  setNonBlock(fd);
  return fd;
}

bool tlsPending(int listenFd, int waitMs) { return waitFd(listenFd, false, waitMs); }

static int connectLocal(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  sockaddr_in a = {};
  a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (sockaddr *)&a, sizeof(a))) { close(fd); return -1; }
  setNonBlock(fd);
  return fd;
}

static bool sendAll(int fd, const uint8_t *p, size_t n) {
  while (n) {
    int r = send(fd, p, n, 0);
    if (r > 0) { p += r; n -= r; continue; }
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && waitFd(fd, true, IO_MS)) continue;
    return false;
  }
  return true;
}

// bytes read, 0 = closed, -1 = error or timeout
static int recvSome(int fd, uint8_t *p, size_t n, uint32_t ms) {
  for (;;) {
    int r = recv(fd, p, n, 0);
    if (r >= 0) return r;
    if (errno != EAGAIN && errno != EWOULDBLOCK) return -1;
    if (!waitFd(fd, false, ms)) return -1;
  }
}

// ------------------------------------------------------------ HTTP helpers
static size_t headerEnd(const char *b, size_t n) {  // length including the blank line, 0 = incomplete
  for (size_t i = 3; i < n; i++)
    if (b[i] == '\n' && b[i - 1] == '\r' && b[i - 2] == '\n' && b[i - 3] == '\r') return i + 1;
  return 0;
}

// Value of a header inside b[0..n), or nullptr. name includes the colon.
static const char *findHeader(const char *b, size_t n, const char *name) {
  size_t ln = strlen(name);
  for (size_t i = 0; i + 1 + ln < n; i++)
    if (b[i] == '\n' && !strncasecmp(b + i + 1, name, ln)) {
      const char *v = b + i + 1 + ln;
      while (*v == ' ') v++;
      return v;
    }
  return nullptr;
}

// ------------------------------------------------------------ one browser connection
struct Conn {
  br_ssl_server_context sc;
  uint8_t recIn[TLS_IN], recOut[TLS_OUT];
  int fd, listenFd;
  uint16_t httpPort;
  uint8_t in[HEAD_MAX + 1], out[BUF + 1];
  size_t inLen;              // bytes of the next request already read
  uint32_t waitingSince; // another connection has been waiting since (0 = none)

  bool someoneWaits() {
    if (!tlsPending(listenFd, 0)) { waitingSince = 0; return false; }
    if (!waitingSince) { waitingSince = nowMs(); if (!waitingSince) waitingSince = 1; }
    return true;
  }

  br_ssl_engine_context *eng() { return &sc.eng; }
  unsigned state() { return br_ssl_engine_current_state(eng()); }

  // Send one piece of finished TLS records. Waits up to ms if the socket is full.
  bool pushOut(uint32_t ms) {
    size_t n;
    uint8_t *p = br_ssl_engine_sendrec_buf(eng(), &n);
    int r = send(fd, p, n, 0);
    if (r > 0) { br_ssl_engine_sendrec_ack(eng(), r); return true; }
    return r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && waitFd(fd, true, ms);
  }

  // Receive TLS bytes. 1 = got some, 0 = nothing within ms, -1 = closed
  int pullIn(int ms) {
    size_t n;
    uint8_t *p = br_ssl_engine_recvrec_buf(eng(), &n);
    int r = recv(fd, p, n, 0);
    if (r > 0) { br_ssl_engine_recvrec_ack(eng(), r); return 1; }
    if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return -1;
    return ms > 0 && waitFd(fd, false, ms) ? 1 : 0;
  }

  bool handshake() {
    uint32_t t0 = nowMs();
    while (nowMs() - t0 < HANDSHAKE_MS) {
      unsigned st = state();
      if (st & BR_SSL_CLOSED) return false;
      if (st & BR_SSL_SENDREC) { if (!pushOut(IO_MS)) return false; }
      else if (st & BR_SSL_SENDAPP) return true;
      else if ((st & BR_SSL_RECVREC) && pullIn(200) < 0) return false;
    }
    return false;
  }

  // One read. 0 = nothing yet, <0 = closed or failed
  int readOnce(uint8_t *p, size_t n, int ms) {
    uint32_t t0 = nowMs();
    for (;;) {
      unsigned st = state();
      if (st & BR_SSL_CLOSED) return -1;
      if (st & BR_SSL_RECVAPP) {
        size_t m;
        uint8_t *b = br_ssl_engine_recvapp_buf(eng(), &m);
        if (m > n) m = n;
        memcpy(p, b, m);
        br_ssl_engine_recvapp_ack(eng(), m);
        return m;
      }
      if (st & BR_SSL_SENDREC) { if (!pushOut(IO_MS)) return -1; continue; }
      int left = ms - (int)(nowMs() - t0);
      int r = pullIn(left);
      if (r < 0) return -1;
      if (r == 0 && left <= 0) return 0;
    }
  }

  bool writeAll(const uint8_t *p, size_t n) {
    while (n) {
      unsigned st = state();
      if (st & BR_SSL_CLOSED) return false;
      if (st & BR_SSL_SENDAPP) {
        size_t m;
        uint8_t *b = br_ssl_engine_sendapp_buf(eng(), &m);
        if (m > n) m = n;
        memcpy(b, p, m);
        br_ssl_engine_sendapp_ack(eng(), m);
        p += m; n -= m;
      } else if (st & BR_SSL_SENDREC) { if (!pushOut(IO_MS)) return false; }
      else return false;
    }
    return true;
  }

  bool flushOut() {
    br_ssl_engine_flush(eng(), 0);
    while (state() & BR_SSL_SENDREC) if (!pushOut(IO_MS)) return false;
    return !(state() & BR_SSL_CLOSED);
  }

  // Reads a request head into `in`. Returns its length, 0 = close the connection.
  size_t readHead() {
    uint32_t t0 = nowMs();
    for (;;) {
      size_t h = headerEnd((char *)in, inLen);
      if (h) return h;
      if (inLen >= HEAD_MAX) return 0;                  // larger than any request the page makes
      int r = readOnce(in + inLen, HEAD_MAX - inLen, 250);
      if (r < 0) return 0;
      inLen += r;
      in[inLen] = 0;
      uint32_t idle = nowMs() - t0;
      if (idle > IDLE_MS || (!inLen && idle > YIELD_IDLE_MS && someoneWaits())) return 0;
    }
  }

  bool fail502() {
    static const char R[] = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    if (writeAll((const uint8_t *)R, sizeof(R) - 1)) flushOut();
    return false;
  }

  // Browser headers can be long, and the web server needs only these
  bool forwardHead(int up, size_t headLen) {
    const char *b = (const char *)in;
    for (size_t i = 0; i < headLen;) {
      size_t e = i;
      while (b[e] != '\n') e++;
      size_t len = e + 1 - i;
      bool keep = i == 0 || !strncasecmp(b + i, "Host:", 5) || !strncasecmp(b + i, "Content-", 8);
      if (keep && !sendAll(up, in + i, len)) return false;
      i = e + 1;
    }
    return sendAll(up, (const uint8_t *)"Connection: close\r\n\r\n", 21);
  }

  // Handles one request. Returns true if the connection can take another one.
  bool serveOne() {
    size_t headLen = readHead();
    if (!headLen) return false;
    if (findHeader((char *)in, headLen, "Transfer-Encoding:")) return false; // browsers don't send this
    const char *cl = findHeader((char *)in, headLen, "Content-Length:");
    size_t body = cl ? strtoul(cl, nullptr, 10) : 0;

    int up = connectLocal(httpPort);
    if (up < 0) return fail502();
    bool ok = forwardHead(up, headLen);
    size_t have = inLen - headLen;
    if (have > body) have = body;
    ok = ok && sendAll(up, in + headLen, have);
    size_t used = headLen + have;
    memmove(in, in + used, inLen - used);
    inLen -= used;
    body -= have;
    uint32_t t0 = nowMs();
    while (ok && body) {
      int r = readOnce(out, body < BUF ? body : BUF, 500);
      if (r < 0 || (r == 0 && nowMs() - t0 > IO_MS)) { ok = false; break; }
      if (r == 0) continue;
      t0 = nowMs();
      ok = sendAll(up, out, r);
      body -= r;
    }
    if (!ok) { close(up); return false; }
    bool again = relayResponse(up);
    if (!flushOut()) again = false;
    close(up);
    return again;
  }

  bool relayResponse(int up) {
    size_t n = 0, h = 0;
    while (!h) {
      if (n >= BUF) return fail502();
      int r = recvSome(up, out + n, BUF - n, UPSTREAM_MS);
      if (r <= 0) return fail502();
      n += r;
      out[n] = 0;
      h = headerEnd((char *)out, n);
    }
    const char *cl = findHeader((char *)out, h, "Content-Length:");
    int code = atoi((char *)out + 9);
    bool chunked = findHeader((char *)out, h, "Transfer-Encoding:") != nullptr;
    size_t left = cl ? strtoul(cl, nullptr, 10) : 0;
    bool untilClose = !cl && !chunked && code != 204 && code != 304;
    bool yield = someoneWaits() && nowMs() - waitingSince > YIELD_BUSY_MS;
    bool keep = !untilClose && !yield;

    // head, with our own Connection header
    for (size_t i = 0; i < h - 2;) {
      size_t e = i;
      while (out[e] != '\n') e++;
      if (strncasecmp((char *)out + i, "Connection:", 11) && !writeAll(out + i, e + 1 - i)) return false;
      i = e + 1;
    }
    const char *c = keep ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    if (!writeAll((const uint8_t *)c, strlen(c))) return false;

    // body
    static const char END[] = "\r\n0\r\n\r\n";      // last chunk (our JSON never contains this)
    char tail[7] = {0};
    size_t off = h;
    for (;;) {
      size_t m = n - off;
      if (m) {
        if (cl && m > left) m = left;
        if (!writeAll(out + off, m)) return false;
        left -= cl ? m : 0;
        if (chunked) {
          if (m >= 7) memcpy(tail, out + off + m - 7, 7);
          else { memmove(tail, tail + m, 7 - m); memcpy(tail + 7 - m, out + off, m); }
          if (!memcmp(tail, END, 7)) return keep;
        }
      }
      if (!chunked && !untilClose && !left) return keep;
      int r = recvSome(up, out, BUF, UPSTREAM_MS);
      if (r <= 0) return false;                    // end of an unsized body, or cut off
      off = 0; n = r;
    }
  }
};

// ------------------------------------------------------------ server
int tlsServe(int listenFd, uint16_t httpPort, const TlsIdentity &id, uint32_t idleExitMs) {
  br_x509_certificate chain = {(unsigned char *)id.cert, id.certLen};
  br_ec_private_key sk = {BR_EC_secp256r1, (unsigned char *)id.key, sizeof(id.key)};
  Conn *c = (Conn *)calloc(1, sizeof(Conn));
  if (!c) return -1;

  uint32_t last = nowMs();
  while (nowMs() - last < idleExitMs) {
    if (!tlsPending(listenFd, 500)) continue;
    int fd = accept(listenFd, nullptr, nullptr);
    if (fd < 0) continue;
    setNonBlock(fd);
    int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    c->fd = fd; c->listenFd = listenFd; c->httpPort = httpPort;
    c->inLen = 0; c->waitingSince = 0;

    // TLS 1.2, ECDHE + ECDSA P-256 + ChaCha20-Poly1305: forward secret, fast without
    // hardware AES, and supported by every current browser
    br_ssl_server_init_minf2c(&c->sc, &chain, 1, &sk);
    br_ssl_engine_set_ec(c->eng(), &br_ec_p256_m31);
    br_ssl_server_set_single_ec(&c->sc, &chain, 1, &sk, BR_KEYTYPE_SIGN, BR_KEYTYPE_EC, &br_ec_p256_m31, br_ecdsa_i31_sign_asn1);
    br_ssl_engine_set_buffers_bidi(c->eng(), c->recIn, sizeof(c->recIn), c->recOut, sizeof(c->recOut));
    uint8_t seed[32];
    randomBytes(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(c->eng(), seed, sizeof(seed));
    if (br_ssl_server_reset(&c->sc) && c->handshake()) while (c->serveOne()) {}
    if (!(c->state() & BR_SSL_CLOSED)) {
      br_ssl_engine_close(c->eng());
      if (c->state() & BR_SSL_SENDREC) c->pushOut(200);
    }
    close(fd);
    last = nowMs();
  }
  free(c);
  return 0;
}
