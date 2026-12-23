<div align="center">

# MImage

**Rápido, offline, seguro y privado: el gestor nativo de fotos para Windows**

[English](README.md) · [简体中文](README.zh-CN.md) · **Español**

[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D4?style=flat-square)](#requisitos-del-sistema-y-dependencias)
[![Release](https://img.shields.io/github/v/release/Merrick-Charles/MImage?style=flat-square)](https://github.com/Merrick-Charles/MImage/releases)
[![License](https://img.shields.io/badge/License-GPL--3.0-blue.svg?style=flat-square)](LICENSE)

</div>

---

## Índice

- [Ventajas principales](#ventajas-principales)
- [Paso 1: Descarga e instalación](#paso-1-descarga-e-instalación)
- [Paso 2: Importar fotos y uso diario](#paso-2-importar-fotos-y-uso-diario)
- [Paso 3: Descargar e importar mapas sin conexión (opcional)](#paso-3-descargar-e-importar-mapas-sin-conexión-opcional)
- [Paso 4: Búsqueda semántica local con IA (opcional)](#paso-4-búsqueda-semántica-local-con-ia-opcional)
- [Requisitos del sistema y dependencias](#requisitos-del-sistema-y-dependencias)
- [Compilación y empaquetado](#compilación-y-empaquetado)
- [Datos, seguridad y privacidad](#datos-seguridad-y-privacidad)
- [Solución de problemas](#solución-de-problemas)
- [Licencia](#licencia)

---

## Ventajas principales

- **Rendimiento nativo sin concesiones**
  - Desarrollado en **C++20 y WinUI 3** puro, ágil desde el primer arranque y libre del peso de un navegador incrustado.
  - **SQLite FTS5** (búsqueda instantánea por nombre, metadatos, cámara, etiquetas y lugar) junto a un índice espacial **R-Tree** para respuestas inmediatas en el mapa.
  - Línea de tiempo virtualizada y barra lateral con animaciones **GPU Composition**, plegable en una elegante franja de iconos de 48 px.
  - Planificador de cuatro prioridades (vista previa / área visible / precarga / miniaturas) con caché de `768 px` y vistas previas de `2400 px` (**JPEG Q92**, `PipelineVersion = 9`).
  - Límite de decodificación de **`300 MP / 32768 px` por lado**: las fotos 8K y 50–64 MP se abren a resolución nativa; las de 100–300 MP combinan una capa base `8K` con teselas ROI bajo demanda al acercar.
- **Mapas offline listos al instante**
  - Incluye mapa base de `4,7 MB` (`default.mbtiles`) y geocodificador inverso offline de `16,3 MB` (`geocoder.db`) para explorar tus viajes por ciudad y distrito sin internet.
  - El mapa HD (`default.pmtiles`) se distribuye por separado y se conserva al actualizar. El paso 3 explica también cómo descargar una sola ciudad o región.
- **Seguridad por aislamiento y gestión no destructiva**
  - **`MImageDecodeWorker.exe`** encierra vídeos, RAW, archivos `>= 100 MiB`, cabeceras corruptas y extensiones falsas dentro de un **Windows Job Object (límite de 3 GiB, cierre automático)** con control de tiempos, manteniendo la interfaz siempre estable.
  - Confirmación escalonada al retirar fotos (panel flotante individual / diálogo modal múltiple) y **Deshacer durante 5 segundos**; **nunca borra tus archivos originales del disco**.
  - La descarga integrada verifica el **SHA-256** de cada parte y del mapa completo con el manifiesto y comprueba la cabecera. Para la importación local, verifica los archivos como se indica en el paso 3.
- **Privacidad absoluta**
  - **Cero telemetría y cero subidas.** WebView2 + MapLibre GL JS aplica una **CSP estricta** que impide cualquier tráfico externo; GitHub solo se consulta al pulsar **Descargar teselas HD**.
  - El servicio local de IA escucha exclusivamente en `127.0.0.1` con un token aleatorio de 32 bytes (`BCryptGenRandom`) entregado únicamente por variable de entorno.
- **Amplia compatibilidad y despliegue autocontenido**
  - **33 formatos multimedia**: 27 de imagen (JPEG, PNG, HEIC/HEIF, AVIF, WebP, TIFF, BMP, GIF y 14 RAW: `.dng` `.cr2` `.cr3` `.nef` `.arw` `.orf` `.rw2` `.pef` `.raf` `.3fr` `.mef` `.mrw` `.x3f` `.erf`) + 6 de vídeo para miniaturas (`.mp4` `.mov` `.m4v` `.mkv` `.avi` `.wmv`).
  - Incluye Windows App SDK 2.1 y VC++ 14.3 CRT listos para ejecutar.

---

## Paso 1: Descarga e instalación

Elige **una** descarga de [MImage v1.1.0](https://github.com/Merrick-Charles/MImage/releases/tag/v1.1.0) para Windows x64. Ambas incluyen la misma aplicación, las fuentes y el mapa básico.

| Descarga | Tamaño | Cuál elegir |
| :--- | ---: | :--- |
| [`MImage-v1.1.0-win-x64-Setup.exe`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/MImage-v1.1.0-win-x64-Setup.exe) | 38,64 MiB | **Instalador (recomendado)** · Sigue el asistente. El acceso directo en el escritorio es opcional. |
| [`MImage-v1.1.0-win-x64-Portable.zip`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/MImage-v1.1.0-win-x64-Portable.zip) | 53,22 MiB | **Portátil** · Extrae el ZIP completo y abre `MImageNew.exe`. Conserva las DLL y subcarpetas. |
| [`SHA256SUMS.txt`](https://github.com/Merrick-Charles/MImage/releases/download/v1.1.0/SHA256SUMS.txt) | 199 B | Sumas SHA-256 de ambas descargas. |

### Verificar la descarga con PowerShell

Los archivos se actualizaron sin cambiar el número de versión. En la carpeta de descargas, ejecuta el comando del archivo elegido. Si el resultado no coincide con el valor indicado, vuelve a descargarlo antes de abrirlo.

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath .\MImage-v1.1.0-win-x64-Setup.exe | Select-Object -ExpandProperty Hash
# cd4dc1cb2bd9f1c2086244279aa34a8ff3013fe5afdfa42ce6cbb647d86784b6

Get-FileHash -Algorithm SHA256 -LiteralPath .\MImage-v1.1.0-win-x64-Portable.zip | Select-Object -ExpandProperty Hash
# 8c1ad2de8a35213ddb664ff2699c98b92426dc8355ba519893f00cf50c90ba02
```

---

## Paso 2: Importar fotos y uso diario

**Idioma de la interfaz** · Al iniciar MImage por primera vez, se usa chino simplificado si el idioma de Windows es chino e inglés en los demás casos. En **Settings → Appearance → Language** (设置 → 外观 → 界面语言), elige **Follow system**, **简体中文** o **English**. El cambio se aplica de inmediato y se guarda en el equipo. Selecciona **Follow system** para volver a usar el idioma de Windows.

1. **Importar biblioteca**: entra en **Ajustes → Biblioteca → Importar carpeta de fotos (`设置 → 图库 → 导入文件夹照片`)** → **Seleccionar carpeta (`选择文件夹`)** y elige tu directorio de fotos.
2. **Seguir las tareas**: abre **Tareas en segundo plano (`后台任务`)** abajo a la izquierda para ver las 4 colas en vivo o pulsar **Pausar miniaturas (`暂停生成缩略图`)**.
3. **Personalizar la vista**: cambia el tema en **Ajustes → Apariencia (`外观`)**; elige recorte cuadrado o proporción original en **Miniaturas (`缩略图显示`)**.
4. **Explorar sin conexión**: activa **Ajustes → Reconocimiento de ubicación (`照片地点识别`) → `自动解析拍摄地点`**. En **Mapa (`地图`)**, pulsa **Ver todas las fotos (`查看全部照片`)** o selecciona un grupo y pulsa **Ver fotos de la ciudad (`查看城市照片`)**.
5. **Ordenar sin riesgo**: quitar elementos solo actualiza el índice; dispones de 5 segundos para deshacer.

---

## Paso 3: Descargar e importar mapas sin conexión (opcional)

El mapa incluido muestra los contornos del mundo y la ubicación de las fotos sin conexión. Para ver más carreteras, edificios y cursos de agua, elige una opción. La ubicación de las fotos procede de sus datos GPS.

| Qué necesitas | Cómo obtenerlo |
| --- | --- |
| El mapa HD de MImage (**solo China / CN**) | Abre **Map → Download HD Tiles** |
| Descargar los archivos a mano o instalarlos en otro equipo sin conexión | Descarga la [parte 1][part1] y la [parte 2][part2] y pulsa **Import Tiles** |
| **Europa, EE. UU., Japón u otra región o ciudad** | Ejecuta **`FetchMapTiles.ps1`** en PowerShell (descarga e instala desde [Protomaps][downloads]) |

El paquete [map-tiles-v1][release] cubre China y zonas vecinas (73,4°–135,2° E, 18°–53,6° N, niveles de zoom 0–13). Fuera de estos límites pueden faltar detalles. El archivo ocupa 3.292.325.542 bytes (unos 3,07 GiB, indicados como ~3,14 GB en la aplicación). Reserva **al menos 7 GB libres** en la unidad del sistema durante la descarga y la unión de las partes.

### Descargar desde MImage

1. Abre **Map** y pulsa **Download HD Tiles** en la tarjeta del mapa. MImage lee el [manifiesto][manifest] y descarga las dos partes desde GitHub con la configuración del proxy de Windows.
2. Pulsa **Pause/Cancel** para guardar el progreso y **Resume/Retry** para continuar. Los archivos temporales se guardan en `%LOCALAPPDATA%\MImage\Map\Tiles\_download\`.
3. MImage compara los valores SHA-256 de las partes y del archivo completo con el manifiesto, comprueba la cabecera, limpia los archivos temporales y actualiza el mapa. Acércate a una ciudad de la zona para comprobar el detalle de las calles. Ya puedes usar el mapa sin conexión.

### Descargar con el navegador e importar los archivos

1. Descarga las dos partes desde **Assets** en la [página de GitHub][release] o con los enlaces de la tabla. Guarda ambos archivos en la misma carpeta con sus nombres originales, sin descomprimirlos. Si el equipo de destino no tiene conexión, copia allí los dos archivos.
2. Abre PowerShell en esa carpeta y ejecuta `Get-FileHash -Algorithm SHA256 -Path .\default.pmtiles.part1, .\default.pmtiles.part2`. Compara cada valor con la tabla. **La importación local comprueba la cabecera, pero no compara los valores SHA-256 con el manifiesto.** La primera parte por sí sola puede superar la comprobación de cabecera.
3. En **Map → Import Tiles**, mantén pulsada **Ctrl**, selecciona las dos partes y pulsa **Abrir**. MImage las ordena, las une y actualiza el mapa. Si ya tienes un archivo completo `.pmtiles` o `.mbtiles`, selecciona solo ese archivo. Evita seleccionar varios mapas independientes a la vez.

| Archivo | Bytes | SHA-256 |
| --- | ---: | --- |
| [`default.pmtiles.part1`][part1] | 1,717,986,918 | `6918615bf1c3c6713839b42176b4dd24dd0d368a918316d25ac84d2192456db7` |
| [`default.pmtiles.part2`][part2] | 1,574,338,624 | `5e034f03323448c4c1e183d87755abf188588f1d637a7771540d9c9a77c35938` |
| Unido `default.pmtiles` | 3,292,325,542 | `753c2af82780bfe9046f669172e726546bc7f6cde9fec65c0c6b52a2ef70d5f0` |

Para unir las partes manualmente, abre el **Símbolo del sistema (CMD)** en la carpeta de descarga. Comprueba que el nombre de salida esté libre y ejecuta estos comandos. Compara el SHA-256 con la tabla e importa solo `default.pmtiles`.

```bat
copy /-Y /B default.pmtiles.part1+default.pmtiles.part2 default.pmtiles
certutil -hashfile default.pmtiles SHA256
```

### Descargar y verificar las partes con PowerShell

Ejecuta estos comandos en Windows con `curl.exe` disponible. Los archivos se guardan en `%USERPROFILE%\MImage-Map-v1`. Si se interrumpe la descarga, vuelve a ejecutar los comandos. Cuando aparezcan dos líneas con `OK`, sigue el paso 3 anterior. Si aparece `SHA-256 mismatch`, mueve el archivo indicado a otra carpeta y repite el proceso.

```powershell
$base = 'https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1'
$dir = Join-Path $HOME 'MImage-Map-v1'
New-Item -ItemType Directory -Force -Path $dir -ErrorAction Stop | Out-Null
$json = curl.exe -fsSL --retry 3 "$base/manifest.json"
if ($LASTEXITCODE -ne 0) { throw 'Manifest download failed' }
$manifest = ($json -join "`n") | ConvertFrom-Json -ErrorAction Stop
foreach ($n in 1, 2) {
    $name = "default.pmtiles.part$n"
    $file = Join-Path $dir $name
    $part = @($manifest.parts | Where-Object { $_.name -eq $name })
    if ($part.Count -ne 1 -or $part[0].sha256 -notmatch '^[a-f0-9]{64}$') {
        throw "Invalid manifest entry: $name"
    }
    if (!(Test-Path -LiteralPath $file) -or (Get-Item -LiteralPath $file).Length -lt $part[0].size) {
        curl.exe -fL --retry 3 -C - -o $file "$base/$name"
        if ($LASTEXITCODE -ne 0) { throw "Download failed: $name" }
    }
    if ((Get-FileHash -LiteralPath $file -Algorithm SHA256 -ErrorAction Stop).Hash -ne $part[0].sha256) {
        throw "SHA-256 mismatch: $file"
    }
    Write-Output "OK $file"
}
```

### Extraer teselas de otras regiones (Europa, Japón, EE. UU. o cualquier ciudad)

#### Opción 1: Descarga e instalación en un comando con PowerShell (Recomendado)

Usa [tools/FetchMapTiles.ps1](tools/FetchMapTiles.ps1) para descargar automáticamente `pmtiles.exe`, obtener la compilación diaria más reciente de Protomaps, extraer la región elegida, verificar la cabecera e instalarla en `%LOCALAPPDATA%\MImage\Map\Tiles\default.pmtiles`:

```powershell
# Menú interactivo (cn, japan, korea, taiwan, hkmo, singapore, usa, canada, uk, europe, australia, world-low o región personalizada)
irm https://raw.githubusercontent.com/Merrick-Charles/MImage/main/tools/FetchMapTiles.ps1 | iex
```

También puedes ejecutar el script con parámetros directos:

```powershell
# Descargar e instalar Europa (maxzoom=12 por defecto; añade -MaxZoom 13 para más detalle urbano)
.\tools\FetchMapTiles.ps1 -Region europe

# Descargar e instalar Japón, Reino Unido, EE. UU., etc.
.\tools\FetchMapTiles.ps1 -Region japan

# Guardar en la carpeta actual sin reemplazar el mapa activo
.\tools\FetchMapTiles.ps1 -Region europe -NoInstall

# Extraer un área personalizada (obtén coordenadas en https://bboxfinder.com/)
.\tools\FetchMapTiles.ps1 -BBox "138.9,35.2,140.4,36.1" -MaxZoom 15
```

Al finalizar, vuelve a abrir la pestaña **Map** en MImage.

#### Opción 2: Extracción manual con `pmtiles.exe`

Este ejemplo descarga la zona de Shenzhen desde un archivo remoto sin descargar el mapa mundial completo.

1. Descarga la versión para Windows x64 de [go-pmtiles][pmtiles-cli], descomprímela y abre PowerShell en la carpeta que contiene `pmtiles.exe`.
2. Copia el enlace HTTPS directo de un archivo `.pmtiles` reciente de las [compilaciones diarias de Protomaps][builds]. Pégalo cuando se solicite. Los enlaces antiguos caducan. Si aparece un error 404, utiliza uno más reciente.
3. El [comando extract][extract] acepta `--bbox` en el orden **longitud oeste, latitud sur, longitud este, latitud norte**, en grados decimales. Usa valores negativos para el oeste y el sur. `--maxzoom=13` limita el nivel de detalle. Las áreas más grandes y los niveles de zoom más altos suelen requerir más datos.

```powershell
& {
    $source = Read-Host 'Protomaps HTTPS URL (.pmtiles)'
    .\pmtiles.exe extract $source .\shenzhen.pmtiles '--bbox=113.75,22.40,114.65,22.90' --maxzoom=13
    if ($LASTEXITCODE -ne 0) { throw 'Extraction failed' }
    .\pmtiles.exe verify .\shenzhen.pmtiles
    if ($LASTEXITCODE -ne 0) { throw 'Invalid PMTiles archive' }
    .\pmtiles.exe show .\shenzhen.pmtiles
}
```

Revisa los límites y el zoom que muestra `show` e importa `shenzhen.pmtiles` desde **Map → Import Tiles**. Para cubrir el mismo rectángulo que el paquete de MImage, usa `'--bbox=73.4,18,135.2,53.6'` y otro nombre de salida. El contenido y los valores de verificación varían según la fecha.

Usa fuentes que permitan descargas sin conexión y conserva la atribución de los datos. La [política de teselas de OpenStreetMap][osm] prohíbe las descargas masivas desde `tile.openstreetmap.org`.

### Cambiar de mapa y resolver problemas

- **No aparecen los botones de descarga o importación** — La tarjeta se oculta cuando MImage detecta un archivo PMTiles. Si cerraste la tarjeta, vuelve a abrir **Map**. Para sustituir un mapa, cierra MImage, guarda el `.pmtiles` anterior fuera de la carpeta de teselas y vuelve a abrir **Map**.
- **Recuperar el mapa incluido** — La importación local sustituye `default.pmtiles` o `default.mbtiles` del mismo formato en `%LOCALAPPDATA%\MImage\Map\Tiles\`. PMTiles tiene prioridad sobre MBTiles. Para cada formato se busca primero en la carpeta del usuario y luego en `Map\Tiles\` de la aplicación. Cierra MImage, mueve los mapas personalizados fuera de la carpeta del usuario y vuelve a iniciar la aplicación.
- **Mapa en blanco tras importar** — Comprueba el archivo y desplázate a un lugar dentro de sus límites. Los archivos regionales solo cubren el área extraída. Los mapas independientes no se combinan automáticamente. Conserva los originales hasta comprobar que el mapa funciona.

[release]: https://github.com/Merrick-Charles/MImage/releases/tag/map-tiles-v1
[manifest]: https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/manifest.json
[part1]: https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/default.pmtiles.part1
[part2]: https://github.com/Merrick-Charles/MImage/releases/download/map-tiles-v1/default.pmtiles.part2
[pmtiles-cli]: https://github.com/protomaps/go-pmtiles/releases/latest
[builds]: https://maps.protomaps.com/builds/
[extract]: https://docs.protomaps.com/pmtiles/cli#extract
[downloads]: https://docs.protomaps.com/basemaps/downloads
[osm]: https://operations.osmfoundation.org/policies/tiles/

---

## Paso 4: Búsqueda semántica local con IA (opcional)

Los paquetes de Release no incluyen Python ni pesos de modelos; la galería, vistas previas, álbumes, búsqueda EXIF y mapas offline funcionan completos sin IA.

### 1. Estructura de carpetas
Coloca `ai_service/` junto a `MImageNew.exe` (o en una carpeta superior):

```text
MImage/
├─ MImageNew.exe
├─ ai_service/
│  ├─ server.py
│  ├─ engine.py
│  ├─ requirements.txt
│  └─ assets/
│     ├─ image-projection-weight.npy     (requerido por DINOv3)
│     └─ image-projection-bias.npy       (requerido por DINOv3)
├─ .venv-ai/
│  └─ Scripts/python.exe
└─ models/                               (al menos uno)
   ├─ chinese-clip-vit-base-patch16/
   ├─ facebook-dinov3-vitb16/
   ├─ potion-multilingual-128M/
   └─ bge-reranker-base/
```

### 2. Modelos compatibles (nombres exactos)

| Carpeta local | Repositorio Hugging Face | Función | Acceso |
| :--- | :--- | :--- | :--- |
| `chinese-clip-vit-base-patch16` | [`OFA-Sys/chinese-clip-vit-base-patch16`](https://huggingface.co/OFA-Sys/chinese-clip-vit-base-patch16) | Búsqueda texto-imagen e híbrida (recomendado) | Público |
| `facebook-dinov3-vitb16` | [`facebook/dinov3-vitb16-pretrain-lvd1689m`](https://huggingface.co/facebook/dinov3-vitb16-pretrain-lvd1689m) | Similitud visual | Aceptar licencia en HF |
| `potion-multilingual-128M` | [`minishlab/potion-multilingual-128M`](https://huggingface.co/minishlab/potion-multilingual-128M) | Metadatos multilingües ligeros (101 idiomas) | Público |
| `bge-reranker-base` | [`BAAI/bge-reranker-base`](https://huggingface.co/BAAI/bge-reranker-base) | Reordenador opcional (inactividad 300 s) | Público |

### 3. Instalación y descarga (PowerShell)

```powershell
# Abre PowerShell en la carpeta de MImage que contiene ai_service.
# 1. Crear entorno Python 3.12
py -3.12 -m venv .venv-ai
& .\.venv-ai\Scripts\python.exe -m pip install --upgrade pip

# 2. Instalar PyTorch (elige una opción)
# GPU (NVIDIA CUDA 12.8):
& .\.venv-ai\Scripts\pip.exe install torch==2.8.0 torchvision==0.23.0 --index-url https://download.pytorch.org/whl/cu128
# Solo CPU:
# & .\.venv-ai\Scripts\pip.exe install torch torchvision --index-url https://download.pytorch.org/whl/cpu

# 3. Instalar dependencias y CLI de Hugging Face
& .\.venv-ai\Scripts\pip.exe install -r .\ai_service\requirements.txt huggingface_hub

# 4. Descargar modelos
& .\.venv-ai\Scripts\huggingface-cli.exe download OFA-Sys/chinese-clip-vit-base-patch16 --local-dir .\models\chinese-clip-vit-base-patch16
& .\.venv-ai\Scripts\huggingface-cli.exe download minishlab/potion-multilingual-128M --local-dir .\models\potion-multilingual-128M
& .\.venv-ai\Scripts\huggingface-cli.exe download BAAI/bge-reranker-base --local-dir .\models\bge-reranker-base

# DINOv3 (acepta la licencia en Hugging Face primero)
& .\.venv-ai\Scripts\huggingface-cli.exe login
& .\.venv-ai\Scripts\huggingface-cli.exe download facebook/dinov3-vitb16-pretrain-lvd1689m --local-dir .\models\facebook-dinov3-vitb16
```

### 4. Inicio y sincronización
- **Recomendado (gestionado por la app)**: **Ajustes → Búsqueda IA (`设置 → AI 搜索`)** → elige dispositivo (`auto` o `cpu`) → **Iniciar y conectar (`一键启动并连接`)** → **Sincronizar índice (`同步图库索引`)**.
- **Avanzado (manual)**:
  ```powershell
  $env:AI_SERVICE_TOKEN = & .\.venv-ai\Scripts\python.exe -c "import secrets; print(secrets.token_urlsafe(32))"
  Write-Host "Token: $env:AI_SERVICE_TOKEN"

  & .\.venv-ai\Scripts\python.exe -m ai_service.server `
    --catalog-id "my-catalog" `
    --sidecar "$env:LOCALAPPDATA\MImage\ai\my-catalog\index.db" `
    --clip-model-dir .\models\chinese-clip-vit-base-patch16 `
    --potion-model-dir .\models\potion-multilingual-128M `
    --bge-model-dir .\models\bge-reranker-base `
    --model-dir .\models\facebook-dinov3-vitb16 `
    --projection-dir .\ai_service\assets `
    --device auto --port 38780
  ```
  Omite los flags de modelos no descargados e introduce el puerto y token en **Conexión manual (`手动连接（高级）`)**.

---

## Requisitos del sistema y dependencias

- **SO**: Windows 10 (1809 / Build 17763+) o Windows 11 x64; WebView2 Runtime para el mapa ([Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703)).
- **Espacio**: ~`100 MB` (app) · `7 GB` temporales durante descarga del mapa HD (`3,07 GiB` finales) · `1,5–13 GB` si añades IA opcional.
- **Desarrollo**:
  - C++ ([`vcpkg.json`](vcpkg.json)): `sqlite3[rtree,fts5]`, `libraw`, `libheif`, `nlohmann-json`
  - NuGet ([`MImageNew/packages.config`](MImageNew/packages.config)): `Microsoft.WindowsAppSDK 2.1.3`, `Microsoft.Windows.CppWinRT`, `Microsoft.Web.WebView2`, `Microsoft.Windows.ImplementationLibrary`
  - Herramientas: Visual Studio 2022 (C++ + WinUI 3 / Windows SDK), [Inno Setup 6](https://jrsoftware.org/isinfo.php)
  - IA opcional ([`ai_service/requirements.txt`](ai_service/requirements.txt)): Python 3.12, `fastapi`, `uvicorn`, `faiss-cpu`, `model2vec`, `transformers`, `Pillow`, `numpy`, `torch`/`torchvision`

---

## Compilación y empaquetado

Instala Git, MSVC v143, el SDK de Windows y las herramientas de WinUI para C++. Abre Developer PowerShell de VS 2022 en la raíz del repositorio.

Usa la versión independiente de vcpkg indicada abajo. Los comandos instalan con Git la misma revisión que usa la integración continua y activan la integración con MSBuild para tu cuenta de Windows. Elige una ruta libre para `..\vcpkg`. Omite los cuatro primeros comandos solo si ya integraste esa revisión independiente. La versión incluida con Visual Studio requiere una línea base del registro que los manifiestos del proyecto no especifican.

```powershell
git clone https://github.com/microsoft/vcpkg.git ..\vcpkg
git -C ..\vcpkg checkout eae1680538b86f962455c27abca2aad0dc304a4d
..\vcpkg\bootstrap-vcpkg.bat -disableMetrics
..\vcpkg\vcpkg.exe integrate install

msbuild MImageNew.sln -restore -p:RestorePackagesConfig=true -p:VcpkgAutoBootstrap=false -p:Configuration=Release -p:Platform=x64 -m -v:minimal
```

MSBuild restaura los paquetes NuGet de `MImageNew/packages.config` en `packages/`. El proceso de decodificación se compila primero y restaura las dependencias de ambos proyectos según `MImageNew/vcpkg.json`. Si falta `wil/cppwinrt_helpers.h`, revisa el registro de NuGet. Si falta `libraw` o `libheif`, comprueba la integración de vcpkg.

El empaquetado es opcional tras compilar. El instalador requiere Inno Setup 6. Para dividir el mapa también necesitas el archivo local `MImageNew/Map/Tiles/default.pmtiles`.

```powershell
# Empaquetar Setup.exe + Portable.zip + SHA256SUMS.txt
.\tools\PackageRelease.ps1 -Version "1.1.0" -GitHubRepo "Merrick-Charles/MImage"

# Dividir default.pmtiles en partes <2 GiB + manifest.json
.\tools\PackageMapTiles.ps1 -GitHubRepo "Merrick-Charles/MImage" -ReleaseTag "map-tiles-v1"
```

---

## Datos, seguridad y privacidad

- Todos los datos locales residen en **`%LOCALAPPDATA%\MImage\`**: `mimage.db`, `thumbnails\`, `previews\`, `settings.ini`, `diagnostics_*.log`, `Map\Tiles\default.pmtiles` y `ai\`.
- **Cero telemetría y cero subidas**: CSP estricto en WebView2; solo se accede a GitHub al pulsar **Descargar teselas HD**.
- **Procesos aislados**: tanto `MImageDecodeWorker.exe` como el servicio IA opcional se vinculan a un Windows Job Object y se cierran automáticamente al salir.

---

## Solución de problemas

- **Mapa en blanco o error de WebView2**: instala [Microsoft Edge WebView2 Evergreen Runtime](https://go.microsoft.com/fwlink/p/?LinkId=2124703).
- **Descarga lenta o cortada**: pulsa **Pausar/Cancelar** y luego **Reanudar/Reintentar**, o usa **Importación local** con ambos fragmentos.
- **No encuentra el entorno IA**: verifica que `ai_service\server.py` y `.venv-ai\Scripts\python.exe` estén junto a `MImageNew.exe` (o en una carpeta superior).
- **No encuentra modelos**: comprueba que los nombres dentro de `models\` coincidan exactamente con la tabla.
- **Métricas y registros**: disponibles en **Ajustes → Diagnóstico (`运行诊断`)**.

---

## Licencia

**[GNU General Public License v3.0 (GPL-3.0)](LICENSE)** · Avisos de terceros en **[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt)**.
