"""Start the actual standalone process and call it using the compiled C++ client."""
import argparse
import json
import os
import queue
import secrets
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--model-dir', required=True, type=Path)
    parser.add_argument('--reference-dir', required=True, type=Path)
    parser.add_argument('--probe', required=True, type=Path)
    args = parser.parse_args()
    token = secrets.token_urlsafe(32)
    env = os.environ.copy()
    env['AI_SERVICE_TOKEN'] = token
    with tempfile.TemporaryDirectory() as temp:
        db = Path(temp) / 'sidecar.db'

        def start():
            process = subprocess.Popen([sys.executable, '-m', 'ai_service.server',
                '--catalog-id', 'process-test-catalog', '--sidecar', str(db),
                '--model-dir', str(args.model_dir), '--projection-dir', str(Path('ai_service/assets').resolve()),
                '--device', 'cpu', '--port', '0', '--ready-json'],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
            result = queue.Queue()
            threading.Thread(target=lambda: result.put(process.stdout.readline()), daemon=True).start()
            try:
                line = result.get(timeout=90).decode('utf-8').strip()
                if not line.startswith('MIMAGE_AI_READY '):
                    raise RuntimeError('invalid service startup announcement: ' + line)
                info = json.loads(line[len('MIMAGE_AI_READY '):])
                assert info['catalog_id'] == 'process-test-catalog'
                port = info['port']
                for _ in range(100):
                    if process.poll() is not None:
                        raise RuntimeError('service exited during startup')
                    try:
                        if native(port, 'GET', '/health')[0] == 200:
                            return process, port
                    except (subprocess.CalledProcessError, ValueError):
                        pass
                    time.sleep(.1)
                raise TimeoutError('service did not become healthy')
            except BaseException:
                stop(process)
                raise

        def stop(process):
            if process.poll() is None:
                process.terminate()
            try:
                process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=15)
            process.stdout.close()

        def native(port, method, path, body=None):
            payload = b'' if body is None else json.dumps(body, ensure_ascii=False).encode('utf-8')
            result = subprocess.run([str(args.probe.resolve()), str(port), method, path],
                input=payload, capture_output=True, timeout=35, env=env, check=True)
            code, data = result.stdout.split(b'\n', 1)
            return int(code), json.loads(data.decode('utf-8'))

        process, port = start()
        try:
            image = (args.reference_dir / 'box-synthetic.png').resolve()
            status, _ = native(port, 'POST', '/items/batch-upsert',
                {'items': [{'item_id': 1, 'path': str(image), 'revision': 'process-fixture-v1'}]})
            assert status == 200
            deadline = time.monotonic() + 180
            while time.monotonic() < deadline:
                status, progress = native(port, 'GET', '/status')
                if progress['jobs'].get('failed'):
                    raise RuntimeError(str(progress['errors']))
                if progress['jobs'].get('done') == 1:
                    break
                time.sleep(.25)
            else:
                raise TimeoutError('index did not complete')
            assert native(port, 'POST', '/search/item', {'item_id': 1})[1]['hits'][0]['item_id'] == 1
        finally:
            stop(process)
        process, port = start()
        try:
            status, result = native(port, 'POST', '/search/item', {'item_id': 1})
            assert status == 200 and result['hits'][0]['item_id'] == 1
            print(json.dumps({'standalone_process': 'passed', 'native_call': 'passed',
                              'index_survived_restart': True, 'hits': result['hits']}))
        finally:
            stop(process)


if __name__ == '__main__':
    main()
