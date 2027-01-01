#!/usr/bin/env python3
"""Stands in for the computers that answer WS-Discovery, for run_gui.sh.

  fake_wsd.py <log file>

Prints its address as ADDRESS:PORT (for Z7QT_TEST_WSD), then answers for a
minute:
  PI-BOX     on 127.0.0.1, twice for each question, without its address, which
             has to be asked for
  (no name)  on 127.0.0.2: its address is another computer's (127.0.0.3),
             which must not be asked
  a printer  on 127.0.0.1, which isn't a computer
and an answer that is no XML. The log has the HTTP requests and where to.
"""

import http.server
import re
import socket
import sys
import threading
import time

LOG = sys.argv[1]
NS = ('xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:a="http://schemas.xmlsoap.org/ws/2004/08/addressing" '
      'xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery" xmlns:p="http://schemas.microsoft.com/windows/pub/2005/07" '
      'xmlns:w="http://schemas.xmlsoap.org/ws/2006/02/devprof"')


class Http(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"])).decode()
        with open(LOG, "a") as f:
            f.write(f"{self.server.server_address[0]} {self.path} {'Get' if 'transfer/Get<' in body else '?'}\n")
        data = (f'<?xml version="1.0"?><s:Envelope {NS}><s:Body><w:Hosted><p:Computer>PI-BOX/Workgroup:HOME</p:Computer>'
                '</w:Hosted></s:Body></s:Envelope>').encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


def serve_http(address):
    server = http.server.ThreadingHTTPServer((address, 0), Http)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return f"http://{address}:{server.server_port}/x"


def match(kind, ident, types, address=None):
    return (f'<?xml version="1.0"?><s:Envelope {NS}><s:Header><a:MessageID>urn:uuid:1</a:MessageID></s:Header><s:Body>'
            f'<d:{kind}Matches><d:{kind}Match><a:EndpointReference><a:Address>urn:uuid:{ident}</a:Address></a:EndpointReference>'
            f'<d:Types>{types}</d:Types>' + (f'<d:XAddrs>{address}</d:XAddrs>' if address else '') +
            f'</d:{kind}Match></d:{kind}Matches></s:Body></s:Envelope>').encode()


pi, other = serve_http("127.0.0.1"), serve_http("127.0.0.3")
udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
udp.bind(("127.0.0.1", 0))
udp2 = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
udp2.bind(("127.0.0.2", 0))
udp.settimeout(1)
print("127.0.0.1:%d" % udp.getsockname()[1], flush=True)
end = time.time() + 60
while time.time() < end:
    try:
        data, peer = udp.recvfrom(65535)
    except TimeoutError:
        continue
    text = data.decode()
    if "discovery/Probe<" in text:
        for _ in range(2):
            udp.sendto(match("Probe", "pi", "w:Device p:Computer"), peer)
        udp.sendto(match("Probe", "printer", "w:Device"), peer)
        udp.sendto(b"<not xml", peer)
        udp2.sendto(match("Probe", "evil", "w:Device p:Computer", other), peer)
    elif re.search("discovery/Resolve<.*urn:uuid:pi<", text):
        udp.sendto(match("Resolve", "pi", "w:Device p:Computer", "http://[fe80::1]:5357/x " + pi), peer)
