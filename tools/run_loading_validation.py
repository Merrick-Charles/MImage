"""Reproducible, isolated loading/worker validation; never cleans user data."""
import argparse
import concurrent.futures
import hashlib
import json
import math
import os
import shutil
from pathlib import Path
import statistics
import subprocess
import sys
import threading
import time
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent
def find_msbuild():
    env = os.environ.get('MSBUILD')
    if env and Path(env).exists():
        return Path(env)
    found = shutil.which('msbuild')
    if found:
        return Path(found)
    vswhere = Path(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')) / 'Microsoft Visual Studio' / 'Installer' / 'vswhere.exe'
    if vswhere.exists():
        out = subprocess.check_output(
            [str(vswhere), '-latest', '-requires', 'Microsoft.Component.MSBuild', '-find', r'MSBuild\**\Bin\MSBuild.exe'],
            text=True, encoding='utf-8', errors='replace'
        ).splitlines()
        if out and Path(out[0].strip()).exists():
            return Path(out[0].strip())
    return Path('msbuild')


MSBUILD = find_msbuild()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--raw', type=Path, action='append', default=[])
    parser.add_argument('--image', type=Path, action='append', default=[])
    parser.add_argument('--video', type=Path, action='append', default=[])
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        parser.error('Output must be a new dedicated fixture directory')
    output.mkdir(parents=True)
    raw_files = [path.resolve(strict=True) for path in args.raw]
    raw_before = {str(path): digest(path) for path in raw_files}
    images = [path.resolve(strict=True) for path in args.image]
    videos = [path.resolve(strict=True) for path in args.video]
    media_before = {str(path): digest(path) for path in [*raw_files, *images, *videos]}
    steps = []
    record_lock = threading.Lock()

    def step(name, command, mode=None):
        started = time.perf_counter()
        env = os.environ.copy()
        # Every test explicitly selects its route; do not inherit user settings.
        env['MIMAGE_DECODE_ISOLATION'] = mode or 'off'
        with (output / f'{name}.log').open('w', encoding='utf-8') as log:
            result = subprocess.run([str(item) for item in command], cwd=ROOT, env=env,
                                    stdout=log, stderr=subprocess.STDOUT)
        item = {'name': name, 'command': [str(item) for item in command],
                'exit_code': result.returncode, 'elapsed_seconds': round(time.perf_counter() - started, 3),
                'log': str(output / f'{name}.log'), 'mode': mode or 'off'}
        with record_lock:
            steps.append(item)
            (output / 'steps.json').write_text(json.dumps(steps, indent=2), encoding='utf-8')
            print(f'{name}: exit={result.returncode}', flush=True)
        if result.returncode:
            raise RuntimeError(f'{name} failed; inspect {item["log"]}')

    def build(name, project, *extra, configuration='Debug'):
        step(name, [MSBUILD, project, f'/p:Configuration={configuration}', '/p:Platform=x64',
                    '/m', '/v:minimal', *extra])

    build('build-worker-debug', 'tools/DecodeWorker.vcxproj')
    build('build-worker-faults', 'tools/DecodeWorker.vcxproj',
          '/p:TargetName=MImageDecodeFaultWorker', '/p:DecodeExtraDefines=MIMAGE_WORKER_TEST_FAULTS')
    build('build-isolation', 'tools/DecodeIsolationRegression.vcxproj')
    build('build-loading', 'tools/LoadingRegression.vcxproj')
    build('build-app-debug', 'MImageNew.sln')
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        futures = [pool.submit(build, name, project) for name, project in [
            ('build-search', 'tools/PhotoSearchRegression.vcxproj'),
            ('build-date', 'tools/DatePolicyRegression.vcxproj'),
            ('build-scheduler', 'tools/SchedulerRegression.vcxproj')]]
        for future in futures:
            future.result()
    build('build-gallery-geometry', 'tools/GalleryGeometryRegression.vcxproj')
    build('build-map-native', 'tools/MapNativeRegression.vcxproj')

    worker = ROOT / '_verify_build/decode-worker/Debug/MImageDecodeWorker.exe'
    fault = ROOT / '_verify_build/decode-worker/Debug/MImageDecodeFaultWorker.exe'
    step('cross-validation', [ROOT / '_verify_build/isolation-tests/DecodeIsolationRegression.exe',
                             output / 'matrix', worker, fault, *raw_files])
    for mode in ['off', 'all']:
        command = [ROOT / '_verify_build/loading-tests/LoadingRegression.exe', output / f'loading-{mode}']
        if raw_files:
            command += [raw_files[0], '--tiers']
        step(f'loading-{mode}', command, mode)
        for kind, files in [('image', images), ('video', videos)]:
            for index, path in enumerate(files):
                step(f'{kind}-{index}-{mode}', [ROOT / '_verify_build/loading-tests/LoadingRegression.exe',
                     output / f'{kind}-{index}-{mode}', path, f'--{kind}'], mode)
    step('search', [ROOT / '_verify_build/photo-search-tests/PhotoSearchRegression.exe'])
    step('date', [ROOT / '_verify_build/date-policy-tests/DatePolicyRegression.exe'])
    step('scheduler', [ROOT / '_verify_build/scheduler-tests/SchedulerRegression.exe', output / 'scheduler.db'])
    step('scheduler-integration', [sys.executable, 'tools/verify_scheduler_plan.py'])
    step('gallery-geometry', [ROOT / '_verify_build/gallery-geometry/Debug/GalleryGeometryRegression.exe'])
    step('map-native', [ROOT / '_verify_build/map-native-tests/MapNativeRegression.exe'])
    step('map-bridge', [shutil.which('node') or 'node', 'tools/MapBridgeRegression.cjs'])
    build('build-worker-release', 'tools/DecodeWorker.vcxproj', configuration='Release')
    step('release-worker-cross-validation', [ROOT / '_verify_build/isolation-tests/DecodeIsolationRegression.exe',
         output / 'matrix-release-worker', ROOT / '_verify_build/decode-worker/Release/MImageDecodeWorker.exe', fault])

    assert raw_before == {str(path): digest(path) for path in raw_files}, 'Source RAW changed during tests'
    assert media_before == {path: digest(Path(path)) for path in media_before}, 'Source media changed during tests'
    recipe = ROOT / 'x64/Debug/MImageNew/MImageNew.build.appxrecipe'
    tree = ET.parse(recipe)
    packaged = {node.text for node in tree.iter() if node.tag.endswith('PackagePath')}
    assert 'MImageDecodeWorker.exe' in packaged, 'Worker missing from package recipe'
    assert 'MImageDecodeFaultWorker.exe' not in packaged, 'Test fault worker must never ship'
    deployed = ROOT / 'x64/Debug/MImageNew/MImageDecodeWorker.exe'
    assert digest(deployed) == digest(worker), 'Deployed worker differs from tested worker'

    comparison = json.loads((output / 'matrix/cross-validation.json').read_text(encoding='utf-8'))
    groups = {}
    for case in comparison['cases']:
        group = 'raw-hq' if case['operation'] == 2 else 'raw-preview' if case['operation'] == 1 and case['target'] == 1600 else 'raw-thumbnail' if case['operation'] == 1 and case['success'] else 'standard' if case['success'] else 'failure'
        groups.setdefault(group, []).append(case)
    measurements = {}
    for group, cases in groups.items():
        measurements[group] = {'samples': len(cases)}
        for metric in ['direct_us', 'isolated_us', 'worker_decode_us', 'worker_peak_working_set']:
            samples = sorted(case[metric] for case in cases)
            measurements[group][metric] = {'median': statistics.median(samples),
                                           'p95': samples[math.ceil(len(samples) * .95) - 1]}

    source_files = [
        'MImageNew/Image/DecodeIsolation.cpp', 'MImageNew/Image/DecodeIsolation.h',
        'MImageNew/Image/DecodeWorkerProtocol.h', 'MImageNew/Image/LoadMetrics.h',
        'MImageNew/Image/ThumbnailGenerator.cpp', 'MImageNew/Image/MediaFlight.h',
        'MImageNew/Image/MediaTrace.h', 'MImageNew/Image/SourceIoGate.cpp',
        'MImageNew/Core/DiagnosticLog.cpp', 'MImageNew/Task/TaskQueue.cpp', 'MImageNew/Task/TaskQueue.h',
        'MImageNew/MImageNew.vcxproj', 'MImageNew.sln', 'tools/DecodeWorker.cpp',
        'tools/DecodeWorker.vcxproj', 'tools/DecodeIsolationRegression.cpp',
        'tools/DecodeIsolationRegression.vcxproj', 'tools/LoadingRegression.vcxproj',
        'tools/run_loading_validation.py',
        'MImageNew/Image/ImageDecoder.cpp', 'MImageNew/Image/ImageDecoder.h',
        'MImageNew/Image/ThumbnailGenerator.h', 'MImageNew/Image/MediaFormats.h', 'MImageNew/Image/ExifReader.cpp',
        'MImageNew/Core/GalleryGeometry.h', 'MImageNew/Views/ImageGridPage.xaml',
        'MImageNew/Views/ImageGridPage.xaml.cpp', 'MImageNew/Views/ImageGridPage.xaml.h', 'MImageNew/MainWindow.xaml',
        'MImageNew/Views/MapPage.xaml.cpp', 'MImageNew/Views/MapPage.xaml.h',
        'MImageNew/Map/map.js', 'MImageNew/Map/MapResourceIO.h', 'MImageNew/Map/MapQuery.h',
        'MImageNew/Data/Database.cpp', 'MImageNew/Data/ImageRepository.cpp', 'MImageNew/Data/ImageRepository.h',
        'tools/LoadingRegression.cpp', 'tools/PhotoSearchRegression.cpp',
        'tools/GalleryGeometryRegression.cpp', 'tools/GalleryGeometryRegression.vcxproj',
        'tools/MapNativeRegression.cpp', 'tools/MapNativeRegression.vcxproj', 'tools/MapBridgeRegression.cjs',
    ]
    for name in ['MImageNew/MImageNew.vcxproj', 'tools/DecodeWorker.vcxproj',
                 'tools/DecodeIsolationRegression.vcxproj', 'tools/LoadingRegression.vcxproj']:
        ET.parse(ROOT / name)
    summary = {
        'steps': steps, 'cross_validated_cases': len(comparison['cases']),
        'measurements': measurements, 'source_sha256': {name: digest(ROOT / name) for name in source_files},
        'source_raw_sha256_before_after': raw_before,
        'source_media_sha256_before_after': media_before,
        'worker_sha256': digest(worker), 'deployed_worker_sha256': digest(deployed),
        'package_recipe_sha256': digest(recipe),
        'default_isolation_enabled': False,
        'limits': ['No real Photos/WinUI launch or packaged activation test.',
                   'OS cache uncontrolled; alternate orders do not establish cold-cache performance.',
                   'Exact parity covers the tested fixtures, not every optional codec/camera.',
                   'Isolation is an execution boundary, not a replacement codec or a security sandbox.',
                   'Worker telemetry is separate from the parent; nested stage times must not be summed.'],
    }
    (output / 'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(f'PASS: {len(comparison["cases"])} comparisons; all {len(steps)} build/regression steps; source and package hashes verified', flush=True)


if __name__ == '__main__':
    main()
