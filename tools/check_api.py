"""Contract checks with a local Ollama test double; not a real-model benchmark."""

import argparse
import base64
import concurrent.futures
import hashlib
import http.server
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import threading
import time
import urllib.error
import urllib.request


class OllamaDouble(http.server.BaseHTTPRequestHandler):
    lock = threading.Lock()
    active = 0
    maximum = 0
    malformed = False

    def log_message(self, *_):
        pass

    def do_GET(self):
        body = json.dumps({'models': [{'name': 'test-model'}]}).encode()
        self.send_response(200)
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        assert self.path == '/api/generate'
        assert request['stream'] is False
        assert request['model'] == 'test-model'
        with self.lock:
            type(self).active += 1
            type(self).maximum = max(self.maximum, self.active)
        try:
            time.sleep(0.025)
            generated = 'invalid-json' if self.malformed else json.dumps({'expanded_terms': ['sea']})
            self.send_response(200)
            self.end_headers()
            self.wfile.write(json.dumps({'response': generated}).encode())
        finally:
            with self.lock:
                type(self).active -= 1


def request(base, path, body=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(base + path, data=data, headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(req, timeout=30) as response:
            return response.status, json.load(response)
    except urllib.error.HTTPError as error:
        return error.code, json.load(error)


def receive_exact(connection, count):
    result = b''
    while len(result) < count:
        part = connection.recv(count - len(result))
        if not part:
            raise RuntimeError('Unexpected socket close')
        result += part
    return result


def websocket_query(port, query, early_close=False):
    with socket.create_connection(('127.0.0.1', port), timeout=30) as connection:
        key = base64.b64encode(os.urandom(16)).decode()
        connection.sendall((f'GET /ws/search HTTP/1.1\r\nHost: localhost:{port}\r\n'
                            f'Upgrade: websocket\r\nConnection: Upgrade\r\n'
                            f'Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n').encode())
        header = b''
        while not header.endswith(b'\r\n\r\n'):
            header += receive_exact(connection, 1)
        assert b'101' in header.split(b'\r\n')[0], header
        accept = base64.b64encode(hashlib.sha1(
            (key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest())
        assert accept.lower() in header.lower()
        payload = json.dumps({'query': query}).encode()
        mask = os.urandom(4)
        assert len(payload) < 126
        connection.sendall(bytes([0x81, 0x80 | len(payload)]) + mask +
                           bytes(value ^ mask[i % 4] for i, value in enumerate(payload)))
        if early_close:
            return []
        messages = []
        for _ in range(3):
            first, second = receive_exact(connection, 2)
            assert first == 0x81 and not second & 0x80
            length = second & 0x7f
            if length == 126:
                length = struct.unpack('!H', receive_exact(connection, 2))[0]
            elif length == 127:
                length = struct.unpack('!Q', receive_exact(connection, 8))[0]
            messages.append(json.loads(receive_exact(connection, length)))
        return messages


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--server', required=True)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--output')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    mock = http.server.ThreadingHTTPServer(('127.0.0.1', 0), OllamaDouble)
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    with socket.socket() as reservation:
        reservation.bind(('127.0.0.1', 0))
        port = reservation.getsockname()[1]
    base = f'http://127.0.0.1:{port}'
    env = dict(os.environ, PORT=str(port), DATASET_PATH=str(root / 'tests/data'),
               OLLAMA_HOST=f'http://127.0.0.1:{mock.server_port}', OLLAMA_MODEL='test-model',
               WEB_ROOT=str(root / 'web'), SEARCH_URL=base, SEARCH_THREADS='4')
    log_path = root / 'build' / 'api-check.log'
    log_path.parent.mkdir(exist_ok=True)
    with log_path.open('w', encoding='utf-8') as log:
        process = subprocess.Popen([str(Path(args.server).resolve())], env=env, cwd=root,
                                   stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 20
            while True:
                try:
                    status, body = request(base, '/api/health')
                    assert status == 200 and body == {'status': 'ok', 'ollama': True}
                    break
                except (OSError, urllib.error.URLError):
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError(f'Server did not start; see {log_path}')
                    time.sleep(0.1)
            assert request(base, '/api/search', {'query': 'fox', 'mode': 'keyword'})[0] == 409
            assert request(base, '/api/index', {'threads': 0})[0] == 400
            for count in (1, 4):
                status, body = request(base, '/api/index', {'threads': count})
                assert status == 200 and set(body) == {'status', 'documents_indexed', 'time_ms'}
                assert body['documents_indexed'] == 3
            status, stats = request(base, '/api/stats')
            assert status == 200 and set(stats) == {'documents', 'index_build_time_ms', 'threads_used'}
            assert stats['threads_used'] == 4 and stats['documents'] == 3
            assert request(base, '/api/search', {'query': 'fox', 'mode': 'semantic'})[0] == 400
            assert request(base, '/api/search', {'query': '!!!', 'mode': 'keyword'})[0] == 400
            status, body = request(base, '/api/search', {'query': 'fox dog', 'mode': 'keyword'})
            assert status == 200 and set(body) == {'results', 'time_ms'}
            assert [(r['doc_id'], r['score']) for r in body['results']] == [
                ('a.txt', 2), ('b.txt', 1), ('c.txt', 1)]
            assert all(set(r) == {'doc_id', 'score', 'snippet'} for r in body['results'])
            status, translated = request(base, '/api/search', {'query': '\u043a\u043e\u0441\u043c\u043e\u0441', 'mode': 'keyword'})
            assert status == 200 and [r['doc_id'] for r in translated['results']] == ['c.txt']
            messages = websocket_query(port, 'fox dog')
            assert [m['stage'] for m in messages] == ['query_expansion', 'keyword_search', 'done']
            assert messages[0]['data']['expanded_terms'] == ['sea']
            assert messages[1]['data']['results'] == body['results']
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
                responses = list(executor.map(
                    lambda _: request(base, '/api/search', {'query': 'fox', 'mode': 'keyword'}),
                    range(8)))
            assert all(status == 200 for status, _ in responses)
            assert OllamaDouble.maximum == 1, 'Concurrent generation bypassed the FIFO queue'
            websocket_query(port, 'fox', early_close=True)
            time.sleep(0.1)
            assert process.poll() is None, 'Disconnect terminated server'
            OllamaDouble.malformed = True
            status, fallback = request(base, '/api/search', {'query': 'fox', 'mode': 'keyword'})
            assert status == 200 and [r['doc_id'] for r in fallback['results']] == ['a.txt']
            cli = subprocess.run([str(Path(args.cli).resolve()), 'fox'], env=env, cwd=root,
                                 capture_output=True, text=True, timeout=30)
            assert cli.returncode == 0 and 'a.txt' in cli.stdout, cli.stderr
            with urllib.request.urlopen(base, timeout=5) as response:
                assert response.status == 200 and b'/ws/search' in response.read()
            mock.shutdown()
            mock.server_close()
            status, health = request(base, '/api/health')
            assert status == 200 and health['ollama'] is False
            status, offline = request(base, '/api/search', {'query': 'fox', 'mode': 'keyword'})
            assert status == 200 and [r['doc_id'] for r in offline['results']] == ['a.txt']
            report = {'passed': True, 'ollama': 'local test double, not a real LLM',
                      'documents': 3, 'maximum_parallel_generate': OllamaDouble.maximum,
                      'checks': ['REST contracts', 'validation', 'WebSocket stages',
                                 'concurrent clients', 'early disconnect', 'invalid LLM JSON',
                                 'offline fallback', 'CLI', 'Web UI delivery']}
            if args.output:
                Path(args.output).write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
            print(json.dumps(report, indent=2))
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            mock.server_close()


if __name__ == '__main__':
    main()
