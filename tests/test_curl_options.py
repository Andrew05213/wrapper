"""Exercise the production dlopen curl wrapper against local HTTP/TLS fixtures."""
import http.server
import os
from pathlib import Path
import ssl
import subprocess
import tempfile
import threading
import unittest


class CurlOptionsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.work = Path(cls.temp.name)
        repo = Path(__file__).resolve().parents[1]
        cls.binary = cls.work / 'curl-options'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-O1',
                        '-ffunction-sections', '-fdata-sections', '-I' + str(repo / 'lite'),
                        '-I' + str(repo / 'build/_deps/cjson-src'),
                        str(repo / 'tests/curl_options.cpp'), '-Wl,--gc-sections',
                        '-ldl', '-pthread', '-o', str(cls.binary)], check=True)
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
                        '-keyout', str(cls.work / 'key.pem'), '-out', str(cls.work / 'cert.pem'),
                        '-days', '1', '-subj', '/CN=localhost',
                        '-addext', 'subjectAltName=DNS:localhost'],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def request(self, tls=False, trusted=False, host='localhost', debug=False, ca_bundle=None,
                mode='default', method='POST', tls12=False, redirect=False):
        self.requests = []
        self.handshakes = 0
        self.versions = []
        fixture = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def handle(self):
                try:
                    super().handle()
                except (BrokenPipeError, ConnectionResetError):
                    pass  # expected when curl rejects this fixture's certificate

            def do_POST(self):
                fixture.requests.append('POST')
                body = self.rfile.read(int(self.headers.get('Content-Length', '0')))
                self.send_response(201)
                reply = b'ok' if body == b'a\x00b' else b'wrong-length'
                self.send_header('Content-Length', str(len(reply)))
                self.end_headers()
                self.wfile.write(reply)

            def do_GET(self):
                fixture.requests.append('GET')
                if redirect and self.path == '/':
                    self.send_response(302)
                    self.send_header('Location', '/next')
                else:
                    self.send_response(200)
                self.send_header('Content-Length', '0')
                self.end_headers()

            def log_message(self, *_):
                pass

        class Server(http.server.ThreadingHTTPServer):
            def get_request(self):
                sock, addr = super().get_request()
                if not tls:
                    return sock, addr
                fixture.handshakes += 1
                # A redirect can fail during a *later* handshake.
                ctx = legacy if tls12 or (redirect and fixture.handshakes > 1) else context
                sock.settimeout(4)
                sock = ctx.wrap_socket(sock, server_side=True)
                fixture.versions.append(sock.version())
                return sock, addr

        server = Server(('127.0.0.1', 0), Handler)
        if tls:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            legacy = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            legacy.maximum_version = ssl.TLSVersion.TLSv1_2
            for ctx in (context, legacy):
                ctx.load_cert_chain(self.work / 'cert.pem', self.work / 'key.pem')
        thread = threading.Thread(target=server.serve_forever, args=(0.05,), daemon=True)
        thread.start()
        try:
            env = os.environ.copy()
            env['SSL_CERT_FILE'] = str(self.work / ('cert.pem' if trusted else 'missing.pem'))
            url = f'{"https" if tls else "http"}://{host}:{server.server_port}/'
            command = [str(self.binary), '1' if debug else '0', url, mode, method]
            if ca_bundle is not None:
                command.append(str(ca_bundle))
            result = subprocess.run(command,
                                    env=env, text=True, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            return result.stdout.strip()
        finally:
            server.shutdown()
            server.server_close()
            thread.join()

    def test_real_status_and_binary_post_length(self):
        self.assertEqual(self.request(), '1 201 ok')

    def test_untrusted_certificate_is_rejected(self):
        self.assertEqual(self.request(tls=True), '0 0')

    def test_trusted_certificate_and_hostname(self):
        self.assertEqual(self.request(tls=True, trusted=True), '1 201 ok')
        self.assertEqual(self.request(tls=True, trusted=True, host='127.0.0.1'), '0 0')

    def test_debug_keeps_verification_enabled(self):
        self.assertEqual(self.request(tls=True, debug=True), '0 0')

    def test_optional_tls13_get_and_bounded_fallback(self):
        for mode in ('auto', '1.3'):
            self.assertEqual(self.request(tls=True, trusted=True, method='GET', mode=mode), '1 200')
            self.assertEqual(self.versions, ['TLSv1.3'])
        self.assertEqual(self.request(tls=True, trusted=True, method='GET', mode='auto',
                                      tls12=True), '1 200')
        self.assertEqual(self.handshakes, 2)
        self.assertEqual(self.versions, ['TLSv1.2'])
        self.assertEqual(self.requests, ['GET'])
        self.assertEqual(self.request(tls=True, trusted=True, method='GET', mode='1.3',
                                      tls12=True), '0 0')
        self.assertEqual((self.handshakes, self.requests), (1, []))

    def test_no_fallback_on_certificate_errors_or_redirects(self):
        for mode in ('auto', '1.3'):
            self.assertEqual(self.request(tls=True, method='GET', mode=mode), '0 0')
            self.assertEqual((self.handshakes, self.requests), (1, []))
        self.assertTrue(self.request(tls=True, trusted=True, method='GET', mode='auto',
                                     redirect=True).startswith('0 '))
        self.assertEqual((self.handshakes, self.requests), (2, ['GET']))

    def test_post_is_never_retried(self):
        for mode in ('default', 'auto'):
            self.assertEqual(self.request(tls=True, trusted=True, tls12=True, mode=mode), '1 201 ok')
            self.assertEqual((self.handshakes, self.requests), (1, ['POST']))
        self.assertEqual(self.request(tls=True, trusted=True, tls12=True, mode='1.3'), '0 0')
        self.assertEqual((self.handshakes, self.requests), (1, []))

    def test_explicit_ca_overrides_legacy_environment(self):
        self.assertEqual(self.request(tls=True, ca_bundle=self.work / 'cert.pem'), '1 201 ok')
        self.assertEqual(self.request(tls=True, trusted=True,
                                      ca_bundle=self.work / 'missing.pem'), '0 0')


if __name__ == '__main__':
    unittest.main()
