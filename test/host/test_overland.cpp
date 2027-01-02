// Background phone GPS: sends requests like the Overland app to the real receiver.
#include "overland.h"
#include <Arduino.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

static uint32_t clockMs = 1000;
uint32_t millis() { return clockMs; }

static struct { int n = 0; double lat, lon; float spd, dir, acc, alt; uint32_t t; } got;
bool gpsPhoneFix(double lat, double lon, float s, float c, float acc, float alt, uint32_t e) {
  got.n++; got.lat = lat; got.lon = lon; got.spd = s; got.dir = c; got.acc = acc; got.alt = alt; got.t = e;
  return true;
}

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static int dial() {
  int s = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a = {};
  a.sin_family = AF_INET; a.sin_port = htons(OVERLAND_PORT); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(s, (sockaddr *)&a, sizeof(a))) { perror("connect"); return -1; }
  fcntl(s, F_SETFL, O_NONBLOCK);
  return s;
}

// piece = bytes per write, so headers and numbers are cut at every possible place
static std::string request(const std::string &r, size_t piece = 100000) {
  int s = dial();
  std::string out;
  size_t off = 0;
  for (int i = 0; i < 400000; i++) {
    if (off < r.size()) { ssize_t n = send(s, r.data() + off, std::min(piece, r.size() - off), MSG_NOSIGNAL); if (n > 0) off += n; }
    overlandLoop();
    char b[2048];
    ssize_t n = recv(s, b, sizeof(b), 0);
    if (n > 0) out.append(b, n);
    if (n == 0) break;
  }
  close(s);
  return out;
}
static std::string post(const std::string &body, size_t piece = 100000) {
  return request("POST / HTTP/1.1\r\nHost: 192.168.4.1:8080\r\nContent-Type: application/json\r\nUser-Agent: Overland/1.3 (iPhone; iOS 26.0; "
                 "a very long header that is longer than the line buffer of the device, which has to be cut)\r\ncontent-length: " +
                 std::to_string(body.size()) + "\r\n\r\n" + body, piece);
}

static const char *GEO = "\"geometry\":{\"type\":\"Point\",\"coordinates\":[77.2295001,28.6129002]}";
static std::string props(const char *time, const char *speed = "8.25", const char *acc = "5") {
  return std::string("\"properties\":{\"motion\":[\"driving\",\"other\"],\"speed\":") + speed + ",\"battery_level\":0.8,\"altitude\":216,\"course\":91,"
         "\"extra\":{\"speed\":1},\"note\":\"a \\\"quoted\\\" {text}\",\"wifi\":null,\"timestamp\":\"" + time + "\",\"horizontal_accuracy\":" + acc + ",\"vertical_accuracy\":4}";
}
static bool has(const std::string &s, const char *t) { return s.find(t) != std::string::npos; }

int main() {
  overlandLoop();
  CHECK(!overlandActive());

  // 1. first position: used, and the answer carries the app settings
  std::string one = std::string("{\"locations\":[{\"type\":\"Feature\",") + GEO + "," + props("2027-01-02T12:57:03Z") + "}]}";
  std::string r = post(one);
  CHECK(has(r, "200 OK") && has(r, "\"result\":\"ok\"") && has(r, "\"logging_mode\":\"latest\""));
  CHECK(got.n == 1 && fabs(got.lat - 28.6129002) < 1e-9 && fabs(got.lon - 77.2295001) < 1e-9);
  CHECK(got.spd == 8.25f && got.dir == 91 && got.acc == 5 && got.alt == 216 && got.t == 1798894623u);
  CHECK(overlandActive());

  // 2. next one: no settings. Keys in another order, and cut into single bytes
  clockMs += 1000;
  std::string swapped = "{ \"locations\" : [ { " + props("2027-01-02T12:57:04Z", "-1") + " , \"type\" : \"Feature\", " + GEO + " } ] }";
  for (size_t piece : {1, 2, 3, 7, 64}) {
    got.n = 0; got.lat = 0;
    r = post(swapped, piece);
    CHECK(has(r, "\"result\":\"ok\"") && !has(r, "\"set\""));
    CHECK(got.n == 1 && fabs(got.lat - 28.6129002) < 1e-9 && got.spd == -1 && got.t == 1798894624u);
  }

  // 3. backlog after being offline: only the newest counts, the trip's old start does not
  std::string big = "{\"trip\":{\"distance\":12,\"start_location\":{" + props("2027-01-02T10:00:00Z") + "," + GEO + "}},\"locations\":[";
  for (int i = 0; i < 1000; i++) {
    char t[32]; snprintf(t, sizeof(t), "2027-01-02T11:%02d:%02dZ", i / 60, i % 60);
    big += std::string(i ? "," : "") + "{" + GEO + "," + props(t) + "}";
  }
  big += "],\"current\":{\"geometry\":{\"coordinates\":[77.31,28.71]}," + props("2027-01-02T12:58:00Z") + "}}";
  clockMs += 11000; got.n = 0;
  r = post(big);
  printf("  backlog of %u KB\n", (unsigned)big.size() / 1024);
  CHECK(got.n == 1 && fabs(got.lat - 28.71) < 1e-9 && got.t == 1798894680u);
  CHECK(has(r, "\"set\""));                         // the app is not in "latest" mode: settings again

  // 4. entries that are not positions, and broken data
  got.n = 0;
  r = post(std::string("{\"locations\":[{") + GEO + ",\"properties\":{\"action\":\"started\",\"timestamp\":\"2027-01-02T12:58:01Z\"}}]}");
  CHECK(got.n == 0 && has(r, "\"result\":\"ok\""));  // accepted, or the app sends it for ever
  CHECK(has(post("{\"locations\":[{" + std::string(GEO)), "400"));
  CHECK(has(post("]]]]}}}}"), "400"));
  CHECK(has(post(std::string(5000, '[')), "400"));
  CHECK(has(request("GET / HTTP/1.1\r\n\r\n"), "200 OK"));
  CHECK(got.n == 0);

  // 5. the phone disappears in the middle of a request: the next one works
  int dead = dial();
  CHECK(send(dead, "POST / HTTP/1.1\r\nContent-Le", 27, 0) == 27);
  for (int i = 0; i < 100; i++) overlandLoop();
  clockMs += 3500; overlandLoop();
  got.n = 0; post(one); CHECK(got.n == 1);
  close(dead);

  // 6. quiet for a while: not active any more, and the next ride gets the settings again
  clockMs += 61000;
  CHECK(!overlandActive());
  CHECK(has(post(one), "\"set\""));

  printf(fails ? "%d FAILED\n" : "overland OK\n", fails);
  return fails != 0;
}
