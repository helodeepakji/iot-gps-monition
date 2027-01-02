#include "overland.h"
#include "gps.h"
#include <Arduino.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include <lwip/sockets.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

// ------------------------------------------------------------ JSON
// "2027-01-02T12:57:03Z" -> unix seconds (the app always sends UTC), 0 = unreadable
static uint32_t isoEpoch(const char *s) {
  int y, mo, d, h, mi, se;
  if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) != 6) return 0;
  if (y < 2020 || y > 2100 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
  static const uint16_t before[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
  bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
  uint32_t days = (y - 1970) * 365UL + (y - 1969) / 4 - (y - 1901) / 100 + (y - 1601) / 400 +
                  before[mo - 1] + (leap && mo > 2) + d - 1;
  return days * 86400UL + h * 3600UL + mi * 60UL + se;
}

OverlandParser::Key OverlandParser::keyOf(const char *s) {
  static const struct { const char *name; Key k; } KEYS[] = {
    {"coordinates", K_COORDS}, {"properties", K_PROPS}, {"locations", K_LOCATIONS}, {"timestamp", K_TIME},
    {"speed", K_SPEED}, {"course", K_COURSE}, {"horizontal_accuracy", K_ACC}, {"altitude", K_ALT}};
  for (auto &e : KEYS) if (!strcmp(s, e.name)) return e.k;
  return K_OTHER;
}

void OverlandParser::push(bool object) {
  if (depth >= MAX_DEPTH) { bad = true; return; }
  kind[depth] = key;
  isObj[depth] = object;
  depth++;
  started = true;
  if (key == K_COORDS) coordIdx = 0;
  key = K_OTHER;
  wantValue = false;
}

void OverlandParser::pop() {
  if (!depth) { bad = true; return; }
  depth--;
  Key closed = kind[depth];
  bool obj = isObj[depth];
  // {locations: [ {feature} ]}: a feature closes at depth 2
  if (obj && depth == 2 && kind[1] == K_LOCATIONS) points++;
  // "geometry" and "properties" close inside the feature; the feature is the next object
  // to close that has both. Entries without an accuracy are log notes, not positions.
  bool inside = depth && kind[depth - 1] == K_PROPS;       // an object nested in the properties
  if (obj && closed != K_PROPS && !inside && cur.hasPos && cur.acc >= 0 && cur.epoch) {
    if (!best.hasPos || cur.epoch >= best.epoch) best = cur;
    cur = OverlandFix();
  } else if (obj && depth == 2 && kind[1] == K_LOCATIONS) {
    cur = OverlandFix();
  }
  key = K_OTHER;
}

void OverlandParser::scalar(bool quoted) {
  if (!depth) return;
  Key in = kind[depth - 1];
  if (in == K_COORDS && !quoted) {
    double v = strtod(tok, nullptr);
    if (coordIdx == 0) cur.lon = v;
    else if (coordIdx == 1) { cur.lat = v; cur.hasPos = true; }
    if (coordIdx < 2) coordIdx++;
  } else if (in == K_PROPS && quoted) {
    if (key == K_TIME) cur.epoch = isoEpoch(tok);
  } else if (in == K_PROPS && (isdigit((unsigned char)tok[0]) || tok[0] == '-')) {   // skips null
    float v = strtof(tok, nullptr);
    if (key == K_SPEED) cur.speedMs = v;
    else if (key == K_COURSE) cur.course = v;
    else if (key == K_ACC) cur.acc = v;
    else if (key == K_ALT) cur.alt = v;
  }
  key = K_OTHER;
  wantValue = false;
}

void OverlandParser::put(char c) {
  if (bad) return;
  if (inStr) {
    if (esc) { esc = false; }                       // no name or value we need has escapes
    else if (c == '\\') { esc = true; return; }
    else if (c == '"') {
      inStr = false;
      tok[len] = 0;
      if (depth && isObj[depth - 1] && !wantValue) key = keyOf(tok);
      else scalar(true);
      len = 0;
      return;
    }
    if (len < sizeof(tok) - 1) tok[len++] = c;
    return;
  }
  bool plain = isalnum((unsigned char)c) || c == '-' || c == '+' || c == '.';
  if (plain) { if (len < sizeof(tok) - 1) tok[len++] = c; return; }
  if (len) { tok[len] = 0; scalar(false); len = 0; }
  switch (c) {
    case '"': inStr = true; break;
    case ':': wantValue = true; break;
    case '{': push(true); break;
    case '[': push(false); break;
    case '}': case ']': pop(); break;
    default: break;                                  // comma, spaces
  }
}

// ------------------------------------------------------------ http server
#define IDLE_MS     3000        // phone went away in the middle of a request
#define PER_LOOP    6000        // bytes handled at once, so the map keeps moving
#define CONFIG_GAP  60000UL     // silent for this long = a new ride, send the settings again

static int listenFd = -1, fd = -1;
static uint32_t lastByte = 0, lastFix = 0, lastConfig = 0, lastPost = 0;
static bool everFix = false, everConfig = false, everPost = false;
static OverlandParser parser;
static char line[96];
static uint8_t lineLen;
static bool inBody, isPost;
static long bodyLeft;

// The app takes its settings from the answer: a position every second with full GPS
// accuracy, running in the background, and only the newest one (no queue of old points).
// "trip" is the same for people who press Start Trip in the app.
static const char CONFIG[] =
  "{\"result\":\"ok\",\"set\":{\"send_interval\":\"1s\","
  "\"main\":{\"tracking_mode\":\"standard\",\"desired_accuracy\":\"nav\",\"activity_type\":\"nav\","
  "\"background_indicator\":true,\"pause_automatically\":false,\"logging_mode\":\"latest\","
  "\"min_distance\":\"off\",\"min_time\":\"1s\"},"
  "\"trip\":{\"desired_accuracy\":\"nav\",\"activity_type\":\"nav\",\"background_indicator\":true,"
  "\"pause_automatically\":false,\"logging_mode\":\"latest\",\"min_distance\":\"off\",\"min_time\":\"1s\"}}}";

bool overlandActive() { return everFix && millis() - lastFix < 10000; }

static void nonBlocking(int s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }

static bool openListener() {
  listenFd = socket(AF_INET, SOCK_STREAM, 0);
  if (listenFd < 0) return false;
  int on = 1;
  setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(OVERLAND_PORT);
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(listenFd, (sockaddr *)&a, sizeof(a)) || listen(listenFd, 2)) { close(listenFd); listenFd = -1; return false; }
  nonBlocking(listenFd);
  return true;
}

static void drop() { if (fd >= 0) close(fd); fd = -1; }

static void answer(int code, const char *body) {
  char h[160];
  int n = snprintf(h, sizeof(h), "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                   code, code == 200 ? "OK" : "Bad Request", (unsigned)strlen(body));
  // under 1 KB: always fits the empty send buffer of a new connection
  send(fd, h, n, 0);
  send(fd, body, strlen(body), 0);
  shutdown(fd, SHUT_WR);
  drop();
}

static void finish() {
  if (!isPost) { answer(200, "{\"result\":\"ok\",\"info\":\"Enter this address in the Overland app\"}"); return; }
  if (!parser.complete()) { answer(400, "{\"error\":\"unreadable data\"}"); return; }
  uint32_t now = millis();
  bool newRide = !everPost || now - lastPost > CONFIG_GAP;
  everPost = true; lastPost = now;
  const OverlandFix &b = parser.best;
  if (b.hasPos && gpsPhoneFix(b.lat, b.lon, b.speedMs, b.course, b.acc, b.alt, b.epoch)) { everFix = true; lastFix = now; }
  // more than one point: the settings are not active in the app (yet)
  bool config = newRide || (parser.points > 1 && (!everConfig || now - lastConfig > 10000));
  if (config) { everConfig = true; lastConfig = now; }
  // always "ok", or the app would keep the points and send them again
  answer(200, config ? CONFIG : "{\"result\":\"ok\"}");
}

// One header line is complete. Returns false when the request is finished.
static bool headerLine() {
  line[lineLen] = 0;
  if (lineLen && line[lineLen - 1] == '\r') line[--lineLen] = 0;
  bool empty = lineLen == 0;
  lineLen = 0;
  if (!strncmp(line, "POST ", 5)) isPost = true;
  else if (!strncasecmp(line, "Content-Length:", 15)) bodyLeft = atol(line + 15);
  else if (empty) {
    if (bodyLeft <= 0) { finish(); return false; }
    inBody = true;
  }
  return true;
}

void overlandLoop() {
  uint32_t now = millis();
  if (listenFd < 0) {
    static uint32_t lastTry = 0;
    if (lastTry && now - lastTry < 2000) return;
    lastTry = now ? now : 1;
    if (!openListener()) return;
  }
  if (fd < 0) {
    fd = accept(listenFd, nullptr, nullptr);
    if (fd < 0) return;
    nonBlocking(fd);
    parser.reset();
    lineLen = 0; inBody = isPost = false; bodyLeft = 0;
    lastByte = now;
  }
  static char buf[512];
  for (int total = 0; total < PER_LOOP;) {
    int n = recv(fd, buf, sizeof(buf), 0);
    if (n == 0) { drop(); return; }
    if (n < 0) {
      if ((errno != EAGAIN && errno != EWOULDBLOCK) || now - lastByte > IDLE_MS) drop();
      return;
    }
    lastByte = now;
    total += n;
    int i = 0;
    while (i < n && !inBody) {
      char c = buf[i++];
      if (c == '\n') { if (!headerLine()) return; }
      else if (lineLen < sizeof(line) - 1) line[lineLen++] = c;   // long lines are cut, none of them matter
    }
    if (inBody && i < n) {
      int k = n - i;
      if (k > bodyLeft) k = bodyLeft;
      parser.feed(buf + i, k);
      bodyLeft -= k;
      if (bodyLeft == 0) { finish(); return; }
    }
  }
}
