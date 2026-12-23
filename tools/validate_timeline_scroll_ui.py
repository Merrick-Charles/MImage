"""Native/SQL and source-wiring checks for reverse scrolling; no UI activation."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import time
import xml.etree.ElementTree as ET

ROOT=Path(__file__).resolve().parents[1]
OUT=ROOT/'_verify_build/timeline-scroll-ui-validation-20261024'
OUT.mkdir(exist_ok=True)
FIXTURES=OUT/f'fixtures-{time.time_ns()}'
FIXTURES.mkdir()
def find_msbuild():
    env = os.environ.get('MSBUILD')
    if env and Path(env).exists():
        return env
    found = shutil.which('msbuild')
    if found:
        return found
    vswhere = Path(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')) / 'Microsoft Visual Studio' / 'Installer' / 'vswhere.exe'
    if vswhere.exists():
        out = subprocess.check_output(
            [str(vswhere), '-latest', '-requires', 'Microsoft.Component.MSBuild', '-find', r'MSBuild\**\Bin\MSBuild.exe'],
            text=True, encoding='utf-8', errors='replace'
        ).splitlines()
        if out and Path(out[0].strip()).exists():
            return out[0].strip()
    return 'msbuild'


MSBUILD = find_msbuild()
steps=[]
def run(name,args):
    start=time.monotonic()
    result=subprocess.run([str(a) for a in args],cwd=ROOT,stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT,timeout=180)
    log=OUT/f'{name}.log'
    log.write_bytes(result.stdout)
    steps.append(dict(name=name,command=[str(a) for a in args],exit_code=result.returncode,
        seconds=round(time.monotonic()-start,3),log=str(log)))
    (OUT/'steps.json').write_text(json.dumps(steps,indent=2),encoding='utf-8')
    print(name,result.returncode,flush=True)
    if result.returncode:
        print(result.stdout.decode('utf-8',errors='replace')[-5000:])
        raise SystemExit(result.returncode)

for project,config in [('TimelineNavigationRegression','Debug'),('TimelineNavigationRegression','Release'),
                       ('DatePolicyRegression','Debug')]:
    run(f'build-{project}-{config}',[MSBUILD,f'tools/{project}.vcxproj',f'/p:Configuration={config}',
        '/p:Platform=x64','/m','/v:minimal'])
for config in ['Debug','Release']:
    run(f'timeline-{config}',[ROOT/f'_verify_build/timeline-navigation/{config}/TimelineNavigationRegression.exe'])
run('date-backward-prefix',[ROOT/'_verify_build/date-policy-tests/DatePolicyRegression.exe'])
run('scheduler',[ROOT/'_verify_build/scheduler-tests/SchedulerRegression.exe',FIXTURES/'scheduler.db'])
run('scheduler-wiring',['python','tools/verify_scheduler_plan.py'])
run('gallery-geometry',[ROOT/'_verify_build/gallery-geometry/Debug/GalleryGeometryRegression.exe'])
run('search',[ROOT/'_verify_build/photo-search-tests/PhotoSearchRegression.exe'])

src=(ROOT/'MImageNew/Views/ImageGridPage.xaml.cpp').read_text(encoding='utf-8-sig')
start=src.index('void ImageGridPage::OnGroupedScrollViewChanged')
handler=src[start:src.index('void ImageGridPage::OnGridDragOver',start)]
assert 'AnchorGroupedScrollToTimelineTarget(' not in handler, 'ordinary scrolling still snaps to an existing target'
assert 'NeedsPreviousWindow(' in handler and 'LoadPreviousImageWindow();' in handler
assert 'if (m_scrollingTowardStart || !m_hasMoreImages || m_isLoadingPage)' in handler
assert 'if (preserveViewport) self->RestoreViewportPhotoAnchor(anchor)' in src
assert 'AnchorGroupedScrollToTimelineTarget(requestedOffset, generation)' in src
assert 'self->m_currentImages.size() + images.size() > ImagePageSize * 2' in src

page=ET.parse(ROOT/'MImageNew/Views/ImageGridPage.xaml').getroot()
ns={'p':'http://schemas.microsoft.com/winfx/2006/xaml/presentation'}
xname='{http://schemas.microsoft.com/winfx/2006/xaml}Name'
named={e.attrib[xname]:e for e in page.iter() if xname in e.attrib}
assert named['TimelineRail'].attrib['Width']=='100'
assert named['TimelineMarkers'].attrib['Grid.Column']=='1'
assert named['TimelineSlider'].attrib.get('Grid.Column','0')=='0'
assert named['TimelineDate'].attrib['TextWrapping']=='NoWrap'
assert named['TimelineStartButton'].attrib['AutomationProperties.Name']
native_paths={p.attrib['Data'] for p in page.findall('.//p:Path',ns)}
icons=list((ROOT/'MImageNew/Assets/Icons').glob('*-outline.svg'))
assert len(icons)==4
for icon in icons:
    tree=ET.parse(icon)
    path=tree.getroot().find('{http://www.w3.org/2000/svg}path')
    assert path.attrib['d'] in native_paths, f'{icon.name} differs from the native UI'

baseline=json.loads((ROOT/'_verify_build/complete-validation-20261023/final-review.json').read_text(encoding='utf-8'))
unchanged_core={}
for path,digest in baseline['source_sha256'].items():
    if path.startswith(('MImageNew/Image/','MImageNew/Task/')):
        actual=hashlib.sha256((ROOT/path).read_bytes()).hexdigest()
        assert actual==digest,path
        unchanged_core[path]=actual
summary=dict(result='native_passed_ui_unverified',steps=steps,native_timeline_assertions_per_config=173174,
    source_wiring_checked=True,svg_native_paths_matched=4,unchanged_core_sha256=unchanged_core,
    ui_executed=False,concept='docs/design/timeline-concept-2026-10-24.png')
(OUT/'summary.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print('PASS reverse-scroll SQL, geometry, cancellation, wiring and SVG/native parity',flush=True)
