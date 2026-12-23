"""Exercise the compiled WinHTTP client against the real local DINO service."""
import argparse
import json
import os
import shutil
import socket
import subprocess
import tempfile
import threading
import time
from pathlib import Path

import uvicorn
from ai_service.engine import DinoEncoder, Sidecar
from ai_service.server import make_app


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--model-dir', required=True, type=Path)
    parser.add_argument('--reference-dir', required=True, type=Path)
    parser.add_argument('--probe', required=True, type=Path)
    args = parser.parse_args()
    token = 'native-test-' + 'z' * 40
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        # Ensure request JSON and filesystem handling work with non-ASCII paths.
        fixtures = [root / '红色图像.png', root / '蓝色图像.png']
        for target, name in zip(fixtures, ('box-synthetic.png', 'circle-synthetic.png')):
            shutil.copyfile(args.reference_dir / name, target)
        sidecar = Sidecar(root / 'index.db', 'native-test-catalog',
                          DinoEncoder(args.model_dir, Path('ai_service/assets'), 'cpu'))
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
                raise RuntimeError('service failed to start')

            def native(method, path, body=None, valid_token=True, fingerprint=None):
                env = os.environ.copy()
                env['AI_SERVICE_TOKEN'] = token if valid_token else 'x' * 40
                if fingerprint is None:
                    env.pop('AI_CATALOG_FINGERPRINT', None)
                else:
                    env['AI_CATALOG_FINGERPRINT'] = fingerprint
                payload = b'' if body is None else json.dumps(body, ensure_ascii=False).encode('utf-8')
                result = subprocess.run([str(args.probe.resolve()), str(port), method, path],
                    input=payload, capture_output=True, timeout=35, env=env, check=True)
                code, response = result.stdout.split(b'\n', 1)
                return int(code), json.loads(response.decode('utf-8'))

            assert native('GET', '/health', valid_token=False)[0] == 401
            assert native('GET', '/health')[1]['service'] == 'mimagenew-ai'
            fingerprint = native('GET', '/status')[1]['catalog_fingerprint']
            assert native('POST', '/jobs/pause', {}, fingerprint='0' * 64)[0] == 409
            assert not native('GET', '/status')[1]['paused']
            assert native('POST', '/jobs/pause', {}, fingerprint=fingerprint)[0] == 200
            assert native('GET', '/status', fingerprint=fingerprint)[1]['paused']
            assert native('POST', '/jobs/resume', {}, fingerprint=fingerprint)[0] == 200
            assert native('POST', '/search/item', {'item_id': 9})[0] == 404
            status, response = native('POST', '/items/batch-upsert', {'items': [
                {'item_id': i + 1, 'path': str(path), 'revision': 'native-fixture-v1'}
                for i, path in enumerate(fixtures)]})
            assert status == 200 and all(item['accepted'] for item in response['items'])
            deadline = time.monotonic() + 180
            while time.monotonic() < deadline:
                status, progress = native('GET', '/status')
                if progress['jobs'].get('failed'):
                    raise RuntimeError('indexing failed: ' + str(progress['errors']))
                if progress['jobs'].get('done') == 2:
                    break
                time.sleep(.25)
            else:
                raise TimeoutError('indexing did not complete')
            status, result = native('POST', '/search/item', {'item_id': 1, 'top_k': 2})
            assert status == 200 and [hit['item_id'] for hit in result['hits']] == [1, 2]
            status, filtered = native('POST', '/search/item', {'item_id': 1, 'top_k': 2, 'allowed_ids': [2]})
            assert status == 200 and [hit['item_id'] for hit in filtered['hits']] == [2]
            status, external = native('POST', '/search/image', {'path': str(fixtures[0]), 'top_k': 2})
            assert status == 200 and [hit['item_id'] for hit in external['hits']] == [1, 2]
            print(json.dumps({'native_winhttp': 'passed', 'unauthorized_401': True,
                              'missing_item_404': True, 'unicode_path': True, 'catalog_guard': True,
                              'indexed': 2, 'hits': result['hits'], 'filtered': filtered['hits'],
                              'external': external['hits']}))
        finally:
            server.should_exit = True
            thread.join(35)
            sock.close()
        if thread.is_alive():
            raise RuntimeError('service failed to stop')


if __name__ == '__main__':
    main()
