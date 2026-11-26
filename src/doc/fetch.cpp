#include "doc/backend.hpp"
#include "doc/doc.hpp"

#include "config.hpp"
#include "dispatch.hpp"
#include "log.hpp"

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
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
  int fd = -1;
  for (addrinfo *ai = res; ai && fd < 0; ai = ai->ai_next) {
    fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0)
      continue;
    timeval tv{timeout_sec, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv); // bounds connect()
    if (connect(fd, ai->ai_addr, ai->ai_addrlen)) {
      close(fd);
      fd = -1;
    }
  }
  freeaddrinfo(res);
  if (fd < 0)
    LOG(PRI_ERR, "doc: connect failed to %s:%d\n", host, port);
  return fd;
}

// Wire format: 8-byte BE length, then the payload. 0 means nothing to fetch.
bool receive(int fd, FILE *out, uint64_t &total) {
  unsigned char hdr[8];
  for (size_t have = 0; have < sizeof hdr;) {
    ssize_t got = recv(fd, hdr + have, sizeof hdr - have, 0);
    if (got <= 0) {
      LOG(PRI_ERR, "doc: no header (%s)\n", got < 0 ? strerror(errno) : "eof");
      return false;
    }
    have += got;
  }
  uint64_t len = 0;
  for (unsigned char b : hdr)
    len = len << 8 | b;
  if (!len) {
    LOG(PRI_WRN, "doc: server has nothing to send\n");
    return false;
  }

  char buf[16384];
  for (total = 0; total < len;) {
    ssize_t got =
        recv(fd, buf, std::min<uint64_t>(sizeof buf, len - total), 0);
    if (got <= 0) {
      LOG(PRI_ERR, "doc: fetch cut short at %llu/%llu bytes (%s)\n",
          (unsigned long long)total, (unsigned long long)len,
          got < 0 ? strerror(errno) : "eof");
      return false;
    }
    if (fwrite(buf, 1, got, out) != static_cast<size_t>(got)) {
      LOG(PRI_ERR, "doc: write failed (%s)\n", strerror(errno));
      return false;
    }
    total += got;
  }
  return true;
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

  uint64_t total = 0;
  bool ok = receive(fd, out, total);
  if (fclose(out) && ok) {
    LOG(PRI_ERR, "doc: write failed (%s)\n", strerror(errno));
    ok = false;
  }
  if (ok && rename(part.c_str(), path.c_str())) {
    LOG(PRI_ERR, "doc: rename failed (%s)\n", strerror(errno));
    ok = false;
  }

  if (ok) {
    // The server deletes its only copy on ack, so never before the rename.
    const char ACK = 0x06;
    send(fd, &ACK, 1, MSG_NOSIGNAL);
    LOG(PRI_INF, "doc: fetched %llu bytes into %s\n", (unsigned long long)total,
        path.c_str());
  } else {
    remove(part.c_str());
  }
  close(fd);
  return ok;
}

} // namespace

void doc_fetch(const std::string &path, const char *host, int port) {
  Doc &d = doc_detail::state();
  if (d.fetching)
    return;
  if (!host) {
    LOG(PRI_ERR, "doc: no host to fetch from\n");
    d.fetch_failed = true;
    doc_detail::notify();
    return;
  }
  d.fetching = true;
  d.fetch_failed = false;
  doc_detail::notify();

  std::thread([path, host = std::string(host), port,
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
