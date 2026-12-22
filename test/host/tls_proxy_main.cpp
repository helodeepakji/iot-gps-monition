// Runs src/tls_proxy.cpp on a PC:  bikegps_tls <https port> <http port>
#include "tls_proxy.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
int main(int, char **v) {
  signal(SIGPIPE, SIG_IGN);
  TlsIdentity id;
  if (!tlsMakeIdentity(id)) { puts("identity failed"); return 1; }
  int fd = tlsListen(atoi(v[1]));
  if (fd < 0) { puts("listen failed"); return 1; }
  for (;;) if (tlsServe(fd, atoi(v[2]), id, 20000)) return 1;
}
