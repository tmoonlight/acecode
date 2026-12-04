# A stand-in proxy that asks for sign-in and never lets anything through, plus a
# PAC script that points at it. It logs the first line and the authentication
# headers of every request, so a check can see exactly what a client sent.
# The mac-proxy-check workflow uses it; it also works for a local check.
#
#   python3 fake_signin_proxy.py <port> <log file> [offers, comma separated]
#
# The default offers are Negotiate and Basic.
import socket
import sys
import threading

port = int(sys.argv[1])
log = open(sys.argv[2], "a", buffering=1)
offers = sys.argv[3].split(",") if len(sys.argv) > 3 else ["Negotiate", "Basic realm=\"probe\""]
PAC = ('function FindProxyForURL(url, host) { return "PROXY 127.0.0.1:%d"; }' % port).encode()


def handle(conn):
    try:
        conn.settimeout(10)
        data = b""
        while b"\r\n\r\n" not in data and len(data) < 65536:
            chunk = conn.recv(4096)
            if not chunk:
                break
            data += chunk
        lines = data.split(b"\r\n\r\n")[0].decode("latin-1").split("\r\n")
        first = lines[0] if lines else ""
        auth = [line[:70] for line in lines if line.lower().startswith("proxy-authorization")]
        agent = [line for line in lines if line.lower().startswith("user-agent")]
        log.write("REQ %s | auth=%s | %s\n" % (first, auth, agent))
        if first.startswith("GET") and ".pac" in first:
            conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: application/x-ns-proxy-autoconfig\r\n"
                         b"Content-Length: %d\r\nConnection: close\r\n\r\n" % len(PAC) + PAC)
        else:
            head = "HTTP/1.1 407 Proxy Authentication Required\r\n"
            for offer in offers:
                head += "Proxy-Authenticate: %s\r\n" % offer
            head += "Content-Length: 0\r\nConnection: close\r\n\r\n"
            conn.sendall(head.encode())
    except Exception as error:  # noqa: BLE001
        log.write("ERR %r\n" % (error,))
    finally:
        conn.close()


server = socket.socket()
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("0.0.0.0", port))
server.listen(64)
while True:
    client, _ = server.accept()
    threading.Thread(target=handle, args=(client,), daemon=True).start()
