"""Run a real DINO model through HTTP with synthetic images and a temporary catalog."""
import argparse
import json
import socket
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

import uvicorn
from ai_service.engine import DinoEncoder, Sidecar
from ai_service.server import make_app


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--model-dir', type=Path, required=True)
    parser.add_argument('--reference-dir', type=Path, required=True)
    parser.add_argument('--device', choices=['cpu', 'cuda'], default='cpu')
    args = parser.parse_args()
    token = 'test-token-' + 'z' * 40
    with tempfile.TemporaryDirectory() as temp:
        sidecar = Sidecar(Path(temp) / 'index.db', 'synthetic-catalog',
                          DinoEncoder(args.model_dir, Path('ai_service/assets'), args.device))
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
                time.sleep(.1)
            if not server.started:
                raise RuntimeError('service did not start')
            def request(path, body=None):
                data = None if body is None else json.dumps(body).encode()
                req = urllib.request.Request(f'http://127.0.0.1:{port}' + path, data=data,
                    headers={'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json'})
                with urllib.request.urlopen(req, timeout=10) as response:
                    return json.load(response)
            items = [{'item_id': i + 1, 'path': str((args.reference_dir / name).resolve()), 'revision': 'fixture-v1'}
                     for i, name in enumerate(('box-synthetic.png', 'circle-synthetic.png'))]
            result = request('/items/batch-upsert', {'items': items})
            if not all(item['accepted'] for item in result['items']):
                raise RuntimeError(str(result))
            deadline = time.monotonic() + 180
            while time.monotonic() < deadline:
                status = request('/status')
                if status['jobs'].get('failed'):
                    raise RuntimeError('indexing failed: ' + str(status))
                if status['jobs'].get('done') == 2:
                    break
                time.sleep(.2)
            else:
                raise TimeoutError('indexing did not finish')
            hits = request('/search/item', {'item_id': 1, 'top_k': 2})['hits']
            filtered = request('/search/item', {'item_id': 1, 'top_k': 2, 'allowed_ids': [2]})['hits']
            external = request('/search/image', {'path': items[0]['path'], 'top_k': 2})['hits']
            if ([x['item_id'] for x in hits] != [1, 2] or [x['item_id'] for x in filtered] != [2]
                    or [x['item_id'] for x in external] != [1, 2]):
                raise AssertionError((hits, filtered, external))
            print(json.dumps({'device': args.device, 'indexed': 2, 'hits': hits,
                              'filtered': filtered, 'external': external}))
        finally:
            server.should_exit = True
            thread.join(35)
            sock.close()
        if thread.is_alive():
            raise RuntimeError('service did not stop')


if __name__ == '__main__':
    main()
