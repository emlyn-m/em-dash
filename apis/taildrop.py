import logging
import pathlib
import socket
import subprocess
import threading
import time
from queue import Empty, PriorityQueue

TAILSCALE_BINARY = "/usr/bin/tailscale"
TMPDIR = "./taildrop"
REFRESH = 0  # seconds
TIMEOUT = 10  # seconds

log = logging.getLogger("uvicorn.error.taildrop")


class TaildropRouter:
    def __init__(
        self, binary=TAILSCALE_BINARY, tmp=TMPDIR, refresh=REFRESH, timeout=TIMEOUT
    ):
        self.binary = pathlib.Path(binary)
        self.tmp = pathlib.Path(tmp)
        self.refresh = refresh
        self.timeout = timeout

        if not (self.binary.exists() and self.binary.is_file()):
            raise ValueError(f"tailscale binary file not found at {self.binary}")

        if self.tmp.exists() and not self.tmp.is_dir():
            raise ValueError(f"tmp dir ({self.tmp}) exists + is not a folder.")
        self.tmp.mkdir(exist_ok=True)

        self.__run = True
        self.__last_update = 0
        self.__seen: set[str] = set()
        self.__filecache = PriorityQueue()

    def __ensure_latest(self):
        delay = time.time() - self.__last_update
        if delay < self.refresh:
            return

        fetch_start = time.time()
        subprocess.run(
            [self.binary, "file", "get", "--conflict=rename", self.tmp],
            check=True,
        )

        for file in self.tmp.iterdir():
            if file.name in self.__seen:
                continue
            log.info(f"adding temporary file {file.name}")
            self.__seen.add(file.name)
            self.__filecache.put((file.stat().st_mtime, file.name))
        self.__last_update = fetch_start

    def __pop_oldest(self) -> None | tuple[pathlib.Path, bytes]:
        ret = None
        try:
            (_, file) = self.__filecache.get(block=False)
            log.info(f"sending file {file}")
            self.__seen.remove(file)
            ret = (self.tmp / file, (self.tmp / file).read_bytes())
        except Empty:
            log.warning("no files to send, skipping")

        return ret

    def __recv_loop(self):
        while self.__run:
            try:
                conn, (ip, port) = self.__sock.accept()
            except TimeoutError:
                continue
            try:
                conn.settimeout(self.timeout)

                with conn:
                    log.info(f"rx conn from {ip}:{port}")

                    self.__ensure_latest()
                    serve = self.__pop_oldest()
                    if serve:
                        conn.sendall(serve[1])
                        (serve[0]).unlink()

                    conn.shutdown(socket.SHUT_WR)
            except Exception:
                log.exception("error inside conn handler")

    def bind(self, port: int, host="0.0.0.0"):
        self.__sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.__sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)

        self.__sock.bind((host, port))
        self.__sock.listen(1)
        self.__sock.settimeout(1.0)
        log.info(f"listen {host}:{port}")

        self.__recv_thread = threading.Thread(
            target=self.__recv_loop, args=(), daemon=True
        )
        self.__recv_thread.start()

        return self

    def join(self, timeout: float | None = None):
        self.__recv_thread.join(timeout)

    def close(self):
        self.__run = False
        self.__recv_thread.join()
        self.__sock.close()


if __name__ == "__main__":
    TaildropRouter().bind(4444).join()
