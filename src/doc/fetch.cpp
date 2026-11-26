#include "doc/backend.hpp"
#include "doc/doc.hpp"

#include "config.hpp"
#include "dispatch.hpp"
#include "log.hpp"

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <thread>

namespace ui {

namespace {

int connect_to(const char *host, int port, int timeout_sec) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  char port_buf[6];
  snprintf(port_buf, sizeof port_buf, "%d", port);

  addrinfo *res;
  if (getaddrinfo(host, port_buf, &hints, &res)) {
    LOG(PRI_ERR, "doc: getaddrinfo failed for %s\n", host);
    return -1;
  }
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd >= 0) {
    timeval tv{timeout_sec, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // bounds connect()
    if (connect(fd, res->ai_addr, res->ai_addrlen)) {
      close(fd);
      fd = -1;
    }
  }
  freeaddrinfo(res);
  if (fd < 0)
    LOG(PRI_ERR, "doc: connect failed to %s:%d\n", host, port);
  return fd;
}

// fetch to tmp file + swap to not corrupt file while shown
bool fetch_to(const std::string &path, const char *host, int port,
              int timeout_sec) {
  int fd = connect_to(host, port, timeout_sec);
  if (fd < 0)
    return false;

  std::string part = path + ".part";
  FILE *out = fopen(part.c_str(), "wb");
  if (!out) {
    LOG(PRI_ERR, "doc: can't write %s\n", part.c_str());
    close(fd);
    return false;
  }

  char buf[16384];
  size_t total = 0;
  ssize_t got;
  while ((got = recv(fd, buf, sizeof buf, 0)) > 0) {
    fwrite(buf, 1, got, out);
    total += got;
  }
  close(fd);
  bool ok = fclose(out) == 0 && got == 0 && total > 0;

  if (!ok || rename(part.c_str(), path.c_str())) {
    LOG(PRI_ERR, "doc: fetch failed (%zu bytes, %s)\n", total,
        got < 0 ? strerror(errno) : "eof");
    remove(part.c_str());
    return false;
  }
  LOG(PRI_INF, "doc: fetched %zu bytes into %s\n", total, path.c_str());
  return true;
}

} // namespace

void doc_fetch(const std::string &path) {
  Doc &d = doc_detail::state();
  if (d.fetching)
    return;
  const char *host = get_attr_str("LOG_IP");
  if (!host) {
    LOG(PRI_ERR, "doc: no LOG_IP to fetch from\n");
    d.fetch_failed = true;
    doc_detail::notify();
    return;
  }
  d.fetching = true;
  d.fetch_failed = false;
  doc_detail::notify();

  std::thread([path, host = std::string(host),
               port = (int)get_attr_long("LOG_PORT"),
               timeout = (int)get_attr_long("SHELL_TIMEOUT")] {
    bool ok = fetch_to(path, host.c_str(), port, timeout);
    post_to_main([path, ok] {
      Doc &d = doc_detail::state();
      d.fetching = false;
      d.fetch_failed = !ok || !doc_open(path);
      doc_detail::notify();
    });
  }).detach();
}

} // namespace ui
