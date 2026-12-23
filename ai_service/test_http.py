import json
import socket
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

import uvicorn
from ai_service.engine import Sidecar
from ai_service.server import make_app
from ai_service.test_engine import FakeEncoder


class HttpTests(unittest.TestCase):
    def test_loopback_auth_and_index_search(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            sample = root / 'sample.txt'
            sample.write_text('1,0,0')
            token = 'a' * 40
            sidecar = Sidecar(root / 'index.db', 'http-catalog', FakeEncoder())
            sock = socket.socket()
            sock.bind(('127.0.0.1', 0))
            sock.listen(128)
            port = sock.getsockname()[1]
            server = uvicorn.Server(uvicorn.Config(make_app(sidecar, token), log_level='error'))
            thread = threading.Thread(target=lambda: server.run(sockets=[sock]))
            thread.start()
            try:
                for _ in range(100):
                    if server.started:
                        break
                    time.sleep(.05)
                self.assertTrue(server.started)
                url = f'http://127.0.0.1:{port}'
                with self.assertRaises(urllib.error.HTTPError) as denied:
                    urllib.request.urlopen(url + '/health')
                self.assertEqual(denied.exception.code, 401)

                def request(path, body=None):
                    data = None if body is None else json.dumps(body).encode()
                    req = urllib.request.Request(url + path, data=data, headers={
                        'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json'})
                    with urllib.request.urlopen(req, timeout=5) as response:
                        return json.load(response)

                self.assertEqual(request('/health')['service'], 'mimagenew-ai')
                req = urllib.request.Request(url + '/jobs/pause', data=b'{}', headers={
                    'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json',
                    'X-MImage-Catalog-Fingerprint': '0' * 64})
                with self.assertRaises(urllib.error.HTTPError) as wrong_catalog:
                    urllib.request.urlopen(req)
                self.assertEqual(wrong_catalog.exception.code, 409)
                self.assertFalse(request('/status')['paused'])
                result = request('/items/batch-upsert', {'items': [{'item_id': 7, 'path': str(sample), 'revision': '1'}]})
                self.assertTrue(result['items'][0]['accepted'])
                for _ in range(100):
                    if request('/status')['jobs'].get('done') == 1:
                        break
                    time.sleep(.05)
                hits = request('/search/item', {'item_id': 7, 'top_k': 1})['hits']
                self.assertEqual(hits[0]['item_id'], 7)
                external = request('/search/image', {'path': str(sample), 'top_k': 1})['hits']
                self.assertEqual(external[0]['item_id'], 7)
            finally:
                server.should_exit = True
                thread.join(35)
                sock.close()
            self.assertFalse(thread.is_alive())


if __name__ == '__main__':
    unittest.main()
