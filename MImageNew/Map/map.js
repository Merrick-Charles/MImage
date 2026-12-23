(function () {
    "use strict";

    const defaultCenter = [105, 35];
    const emptyState = document.getElementById("empty-state");
    const english = window.location?.search === "?lang=en";
    const tr = (zh, en) => english ? en : zh;
    document.documentElement.lang = tr("zh-CN", "en");
    document.title = tr("MImage 照片足迹地图", "MImage Photo Map");
    emptyState.textContent = tr("地图已就绪，导入包含 GPS 信息的照片即可展示足迹分布",
        "Import photos with GPS data to see them on the map.");
    const tileState = document.getElementById("tile-state");
    const markerInstances = [];
    const sourceId = "local-basemap";

    const photoThumbnailCache = new Map();
    const persistentClusterCache = new Map();
    const kMaxPhotoThumbnailCache = 4096;
    const kMaxPersistentClusterCache = 1024;

    function setBoundedCacheEntry(cache, key, value, maxEntries) {
        if (cache.has(key)) {
            cache.delete(key);
        }
        cache.set(key, value);
        while (cache.size > maxEntries) {
            const oldestKey = cache.keys().next().value;
            cache.delete(oldestKey);
        }
    }

    function getBoundedCacheEntry(cache, key) {
        if (!cache.has(key)) {
            return undefined;
        }
        const value = cache.get(key);
        cache.delete(key);
        cache.set(key, value);
        return value;
    }
    let photos = [];
    let hasFitInitialBounds = false;
    let mapConfig = null;
    let requestedMapConfig = null;
    let mapConfigFailed = false;
    let pmtilesProtocol = null;
    let renderTimer = null;
    let viewportTimer = null;
    let viewportRequestId = 0;
    let viewportInvalidated = false;
    let lastViewportKey = "";
    let configGeneration = 0;
    let active = true;
    let photoRevision = 0;
    let lastRenderKey = "";
    let emptyFilterMessage = "";
    let isMapMoving = false;
    let forceNextViewport = false;
    let currentTheme = "light";
    const coverageState = document.getElementById("coverage-state");

    function normalizeTheme(theme) {
        return theme === "dark" ? "dark" : "light";
    }

    function applyThemeTokens(theme) {
        currentTheme = normalizeTheme(theme);
        if (document.documentElement && document.documentElement.dataset) {
            document.documentElement.dataset.theme = currentTheme;
        }
        return currentTheme;
    }

    function postMessage(payload) {
        if (window.chrome && window.chrome.webview) {
            window.chrome.webview.postMessage(JSON.stringify(payload));
        }
    }

    function showTileState(message) {
        tileState.textContent = message;
        tileState.style.display = message ? "block" : "none";
    }

    function escapeHtml(value) {
        return String(value || "")
            .replace(/&/g, "&amp;")
            .replace(/</g, "&lt;")
            .replace(/>/g, "&gt;")
            .replace(/"/g, "&quot;")
            .replace(/'/g, "&#39;");
    }

    function escapeAttr(value) {
        return escapeHtml(value).replace(/`/g, "&#96;");
    }

    function toLocations(input) {
        if (Array.isArray(input)) {
            return input;
        }

        if (typeof input === "string" && input.length > 0) {
            return JSON.parse(input);
        }

        return [];
    }

    function blankStyle() {
        return {
            version: 8,
            name: "MImage Private Blank",
            sources: {},
            layers: [
                {
                    id: "background",
                    type: "background",
                    paint: { "background-color": currentTheme === "dark" ? "#18191c" : "#eef0ed" }
                }
            ]
        };
    }

    function addSourceAndLayers(style, source, layers) {
        style.sources[sourceId] = source;
        layers.forEach(function (layer) {
            style.layers.push(layer);
        });
        return style;
    }

    function layerNames(config) {
        const fromConfig = config && Array.isArray(config.vectorLayers)
            ? config.vectorLayers.map(function (layer) { return layer.id || layer.name; }).filter(Boolean)
            : [];
        return fromConfig.length > 0 ? fromConfig : [
            "landuse", "water", "waterway", "building", "transportation", "road", "boundary", "place"
        ];
    }

    function hasLayerName(names, candidates) {
        const lower = names.map(function (name) { return name.toLowerCase(); });
        return candidates.find(function (candidate) {
            return lower.indexOf(candidate.toLowerCase()) >= 0;
        });
    }

    function vectorLayers(config) {
        const names = layerNames(config);
        const layers = [];
        const isDark = currentTheme === "dark";
        const earth = hasLayerName(names, ["earth"]);
        const waterPolygon = hasLayerName(names, ["water", "water_polygon", "ocean"]);
        const waterLine = hasLayerName(names, ["waterway", "water_line", "river"]) || waterPolygon;
        const landcover = hasLayerName(names, ["landcover"]);
        const landuse = hasLayerName(names, ["landuse", "land_use", "park"]);
        const buildings = hasLayerName(names, ["building", "buildings"]);
        const boundaries = hasLayerName(names, ["boundaries", "boundary", "admin"]);
        const roads = hasLayerName(names, ["roads", "transportation", "road", "transportation_name"]);

        if (earth) {
            layers.push({
                id: "earth-fill",
                type: "fill",
                source: sourceId,
                "source-layer": earth,
                paint: { "fill-color": isDark ? "#1c1e22" : "#ebe5d6" }
            });
        }

        if (landcover) {
            layers.push({
                id: "landcover-fill",
                type: "fill",
                source: sourceId,
                "source-layer": landcover,
                paint: {
                    "fill-color": isDark ? [
                        "match",
                        ["get", "kind"],
                        "forest", "#1f2a24",
                        "wood", "#1f2a24",
                        "grass", "#222923",
                        "wetland", "#1d272a",
                        "#202327"
                    ] : [
                        "match",
                        ["get", "kind"],
                        "forest", "#cad8bc",
                        "wood", "#cad8bc",
                        "grass", "#d9e4c9",
                        "wetland", "#c7d8cc",
                        "#dfe8d7"
                    ],
                    "fill-opacity": 0.72
                }
            });
        }

        if (landuse) {
            layers.push({
                id: "landuse-fill",
                type: "fill",
                source: sourceId,
                "source-layer": landuse,
                paint: {
                    "fill-color": isDark ? [
                        "match",
                        ["get", "kind"],
                        "park", "#212b25",
                        "nature_reserve", "#202924",
                        "cemetery", "#222724",
                        "industrial", "#25262b",
                        "school", "#292723",
                        "hospital", "#2c2427",
                        "#222429"
                    ] : [
                        "match",
                        ["get", "kind"],
                        "park", "#cfe3bf",
                        "nature_reserve", "#c8dcbc",
                        "cemetery", "#d1dcc8",
                        "industrial", "#ded8d2",
                        "school", "#e6ddbf",
                        "hospital", "#ead2d0",
                        "#e2dfd2"
                    ],
                    "fill-opacity": 0.58
                }
            });
        }

        if (waterPolygon) {
            layers.push({
                id: "water-fill",
                type: "fill",
                source: sourceId,
                "source-layer": waterPolygon,
                filter: ["==", ["geometry-type"], "Polygon"],
                paint: {
                    "fill-color": isDark ? "#162634" : "#9fc9d2",
                    "fill-opacity": 0.95,
                    "fill-antialias": true
                }
            });
            layers.push({
                id: "water-outline",
                type: "line",
                source: sourceId,
                "source-layer": waterPolygon,
                filter: ["==", ["geometry-type"], "Polygon"],
                paint: {
                    "line-color": isDark ? "#233c52" : "#8bb8c4",
                    "line-width": ["interpolate", ["linear"], ["zoom"], 5, 0.25, 10, 0.7, 13, 1.1],
                    "line-opacity": 0.82
                }
            });
        }

        if (waterLine) {
            layers.push({
                id: "waterway-line",
                type: "line",
                source: sourceId,
                "source-layer": waterLine,
                filter: ["==", ["geometry-type"], "LineString"],
                minzoom: 8,
                layout: {
                    "line-cap": "round",
                    "line-join": "round"
                },
                paint: {
                    "line-color": isDark ? "#233c52" : "#8bb8c4",
                    "line-width": ["interpolate", ["linear"], ["zoom"], 8, 0.55, 11, 1.1, 13, 1.8],
                    "line-opacity": 0.88
                }
            });
        }

        if (buildings) {
            layers.push({
                id: "building-fill",
                type: "fill",
                source: sourceId,
                "source-layer": buildings,
                minzoom: 12,
                paint: { "fill-color": isDark ? "#282b32" : "#c9c2b8", "fill-opacity": 0.72 }
            });
        }

        if (boundaries) {
            layers.push({
                id: "boundary-line",
                type: "line",
                source: sourceId,
                "source-layer": boundaries,
                paint: {
                    "line-color": isDark ? "#4a515d" : "#8f8980",
                    "line-width": ["interpolate", ["linear"], ["zoom"], 3, 0.45, 10, 1.1, 13, 1.6],
                    "line-opacity": 0.7,
                    "line-dasharray": [2, 2]
                }
            });
        }

        if (roads) {
            layers.push({
                id: "road-casing",
                type: "line",
                source: sourceId,
                "source-layer": roads,
                paint: {
                    "line-color": isDark ? "#1a1c20" : "#b5ada3",
                    "line-width": ["interpolate", ["linear"], ["zoom"], 5, 0.8, 10, 3.2, 13, 5.6],
                    "line-opacity": 0.45
                }
            });
            layers.push({
                id: "road-line",
                type: "line",
                source: sourceId,
                "source-layer": roads,
                paint: {
                    "line-color": isDark ? [
                        "match",
                        ["get", "kind"],
                        "highway", "#494e5a",
                        "major_road", "#3c414b",
                        "minor_road", "#30343d",
                        "#2d3139"
                    ] : [
                        "match",
                        ["get", "kind"],
                        "highway", "#f7f0d2",
                        "major_road", "#ffffff",
                        "minor_road", "#ffffff",
                        "#f8f7f3"
                    ],
                    "line-width": ["interpolate", ["linear"], ["zoom"], 5, 0.45, 10, 2.4, 13, 4.3],
                    "line-opacity": 0.9
                }
            });
        }

        return layers.length > 0 ? layers : [{
            id: "local-vector-line",
            type: "line",
            source: sourceId,
            "source-layer": names[0],
            paint: { "line-color": isDark ? "#4a5562" : "#7c8a86", "line-width": 1 }
        }];
    }

    function sourceBounds(config) {
        if (!Array.isArray(config.bounds) || config.bounds.length !== 4) {
            return undefined;
        }

        return config.bounds;
    }

    function rasterStyle(config, tileUrl) {
        const style = blankStyle();
        return addSourceAndLayers(style, {
            type: "raster",
            tiles: [tileUrl],
            tileSize: config.tileSize || 256,
            minzoom: config.minzoom || 0,
            maxzoom: config.maxzoom ?? 18,
            bounds: sourceBounds(config)
        }, [{
            id: "local-raster",
            type: "raster",
            source: sourceId,
            paint: { "raster-fade-duration": 0 }
        }]);
    }

    function vectorStyle(config, source) {
        const style = blankStyle();
        return addSourceAndLayers(style, source, vectorLayers(config));
    }

    function pmtilesTileUrl(config) {
        return `pmtiles://${config.pmtilesUrl}/{z}/{x}/{y}`;
    }

    async function styleForPmtiles(config, generation) {
        if (!window.pmtiles || !window.pmtiles.Protocol) {
            throw new Error("PMTiles runtime is not available.");
        }

        if (!pmtilesProtocol) {
            pmtilesProtocol = new window.pmtiles.Protocol({ metadata: true });
            maplibregl.addProtocol("pmtiles", pmtilesProtocol.tile);
        }

        const archive = new window.pmtiles.PMTiles(config.pmtilesUrl);
        const header = await archive.getHeader();
        let metadata = {};
        try {
            metadata = await archive.getMetadata();
        } catch (_) {
            metadata = {};
        }

        const isRaster = header.tileType === window.pmtiles.TileType.Png ||
            header.tileType === window.pmtiles.TileType.Jpeg ||
            header.tileType === window.pmtiles.TileType.Webp ||
            header.tileType === window.pmtiles.TileType.Avif;
        const mergedConfig = Object.assign({}, config, {
            sourceType: isRaster ? "raster" : "vector",
            minzoom: config.minzoom ?? header.minZoom,
            maxzoom: config.maxzoom ?? header.maxZoom,
            bounds: config.bounds || [header.minLon, header.minLat, header.maxLon, header.maxLat],
            vectorLayers: config.vectorLayers || metadata.vector_layers || []
        });
        if (generation !== configGeneration) return null;
        mapConfig = mergedConfig;

        if (isRaster) {
            return rasterStyle(mergedConfig, pmtilesTileUrl(config));
        }

        return vectorStyle(mergedConfig, {
            type: "vector",
            url: `pmtiles://${config.pmtilesUrl}`
        });
    }

    function styleForMbtiles(config) {
        const tileUrl = config.mbtilesUrl || "https://mimage-tiles.local/mbtiles/{z}/{x}/{y}.pbf";
        const type = String(config.sourceType || "").toLowerCase();
        if (type === "raster") {
            return rasterStyle(config, tileUrl);
        }

        return vectorStyle(config, {
            type: "vector",
            tiles: [tileUrl],
            minzoom: config.minzoom || 0,
            maxzoom: config.maxzoom ?? 14,
            bounds: sourceBounds(config)
        });
    }

    function isCancelledResponse(error) {
        return /\b499\b/.test(String(error && error.message));
    }

    async function styleForPmtilesWithRetry(config, generation) {
        // 499 means the host cancelled the read (page deactivated / request
        // superseded). It is transient, so retry a couple of times.
        for (let attempt = 0; ; ++attempt) {
            try {
                return await styleForPmtiles(config, generation);
            } catch (error) {
                if (attempt >= 2 || !active || generation !== configGeneration || !isCancelledResponse(error)) {
                    throw error;
                }
                await new Promise(function (resolve) { window.setTimeout(resolve, 250 * (attempt + 1)); });
                if (generation !== configGeneration) return null;
            }
        }
    }

    async function applyMapConfig(config) {
        const generation = ++configGeneration;
        requestedMapConfig = config || {};
        mapConfig = requestedMapConfig;
        if (mapConfig && (mapConfig.theme === "dark" || mapConfig.theme === "light")) {
            applyThemeTokens(mapConfig.theme);
        }

        try {
            let style = blankStyle();
            if (mapConfig.pmtilesUrl) {
                style = await styleForPmtilesWithRetry(mapConfig, generation);
                showTileState("");
            } else if (mapConfig.mbtilesUrl) {
                style = styleForMbtiles(mapConfig);
                showTileState("");
            } else {
                showTileState(tr("未发现本地 PMTiles 或 MBTiles 离线底图文件，照片足迹将显示在私密空白底图上", "No local PMTiles or MBTiles map found. Photo locations will appear on a blank map."));
            }

            if (generation !== configGeneration) return;
            mapConfigFailed = false;
            map.setStyle(style, { diff: false });
            applyPrecisionLimits(mapConfig);
        } catch (error) {
            if (generation !== configGeneration) return;
            mapConfigFailed = true;
            showTileState(`${tr("本地地图数据加载失败：", "Could not load local map data: ")}${error.message}`);
            map.setStyle(blankStyle(), { diff: false });
            map.setMaxZoom(18);
        }
    }

    function applyPrecisionLimits(config) {
        // Source maxzoom controls native tile requests; permit overscaling so
        // dense photo locations remain navigable beyond the archive's zoom.
        map.setMinZoom(0);
        map.setMaxZoom(18);
    }

    const map = new maplibregl.Map({
        container: "map",
        locale: english ? {} : {
            "NavigationControl.ZoomIn": "放大",
            "NavigationControl.ZoomOut": "缩小",
            "NavigationControl.ResetBearing": "重置朝向",
            "AttributionControl.ToggleAttribution": "显示或隐藏地图署名",
            "Map.Title": "照片地图"
        },
        style: blankStyle(),
        center: defaultCenter,
        zoom: 3,
        minZoom: 2,
        antialias: true,
        renderWorldCopies: false,
        cancelPendingTileRequestsWhileZooming: true,
        maxTileCacheSize: 128,
        refreshExpiredTiles: false,
        attributionControl: false
    });

    map.addControl(new maplibregl.NavigationControl({ showCompass: true }), "top-right");
    map.addControl(new maplibregl.AttributionControl({ compact: true }), "bottom-right");

    function metersPerPixelAtLatitude(latitude, zoom) {
        const clampedLatitude = Math.max(-85, Math.min(85, latitude || 0));
        return Math.cos(clampedLatitude * Math.PI / 180) * 2 * Math.PI * 6378137 / (256 * Math.pow(2, zoom));
    }

    function clusterSizeForZoom(zoom, latitude) {
        let baseSize = 220;
        if (zoom >= 16) baseSize = 52;
        else if (zoom >= 14) baseSize = 74;
        else if (zoom >= 12) baseSize = 96;
        else if (zoom >= 9) baseSize = 130;
        else if (zoom >= 7) baseSize = 400;
        else if (zoom >= 6) baseSize = 750;
        else if (zoom >= 4) baseSize = 380;
        else baseSize = 95;

        const maxClusterDistanceMeters = 1500000;
        const metersPerPixel = metersPerPixelAtLatitude(latitude, zoom);
        const distanceLimitedSize = Math.floor(maxClusterDistanceMeters / Math.max(1, metersPerPixel));
        return Math.max(8, Math.min(baseSize, distanceLimitedSize));
    }

    function groupVisiblePhotos() {
        const zoom = map.getZoom();
        const bounds = map.getBounds();
        const bucketSize = clusterSizeForZoom(zoom, bounds.getCenter().lat);
        const buckets = new Map();
        const container = map.getContainer();
        const maxX = container.clientWidth + 74;
        const maxY = container.clientHeight + 74;

        photos.forEach(function (photo) {
            if (!bounds.contains([photo.longitude, photo.latitude])) {
                return;
            }

            const point = map.project([photo.longitude, photo.latitude]);
            if (point.x < -74 || point.y < -74 ||
                point.x > maxX || point.y > maxY) return;
            const key = `${Math.floor(point.x / bucketSize)}:${Math.floor(point.y / bucketSize)}`;
            let bucket = buckets.get(key);
            if (!bucket) {
                bucket = {
                    photos: [],
                    latSum: 0,
                    lonSum: 0,
                    minLatitude: photo.latitude,
                    maxLatitude: photo.latitude,
                    minLongitude: photo.longitude,
                    maxLongitude: photo.longitude
                };
                buckets.set(key, bucket);
            }

            bucket.photos.push(photo);
            bucket.latSum += photo.latitude;
            bucket.lonSum += photo.longitude;
            bucket.minLatitude = Math.min(bucket.minLatitude, photo.latitude);
            bucket.maxLatitude = Math.max(bucket.maxLatitude, photo.latitude);
            bucket.minLongitude = Math.min(bucket.minLongitude, photo.longitude);
            bucket.maxLongitude = Math.max(bucket.maxLongitude, photo.longitude);
        });

        return Array.from(buckets.values()).map(function (bucket) {
            const count = bucket.photos.length;
            return {
                photos: bucket.photos,
                latitude: bucket.latSum / count,
                longitude: bucket.lonSum / count,
                minLatitude: bucket.minLatitude,
                maxLatitude: bucket.maxLatitude,
                minLongitude: bucket.minLongitude,
                maxLongitude: bucket.maxLongitude
            };
        });
    }

    function clusterTitle(cluster) {
        if (cluster.photos.length === 1) {
            return cluster.photos[0].displayName || cluster.photos[0].filename || tr("照片", "Photo");
        }

        const named = cluster.photos.find(function (photo) {
            return photo.displayName && photo.displayName.length > 0;
        });
        return named ? named.displayName : `${cluster.photos.length}${tr(" 张照片", " photos")}`;
    }

    function getClusterDisplayPhotos(cluster) {
        const spatialKey = `${Math.round(cluster.latitude * 1000)}:${Math.round(cluster.longitude * 1000)}`;
        let maxPhotoId = 0;
        for (let i = 0; i < cluster.photos.length; ++i) {
            const p = cluster.photos[i];
            if (p.id > maxPhotoId) maxPhotoId = p.id;
            if (!p.thumbnailUri) {
                const cachedUri = getBoundedCacheEntry(photoThumbnailCache, p.id);
                if (cachedUri !== undefined) {
                    p.thumbnailUri = cachedUri;
                }
            }
        }
        const cached = persistentClusterCache.get(spatialKey);
        if (cached && cached.maxPhotoId === maxPhotoId && cached.photoCount === cluster.photos.length) {
            let hasMissing = false;
            for (let i = 0; i < cached.displayPhotos.length; ++i) {
                const dp = cached.displayPhotos[i];
                if (!dp.thumbnailUri) {
                    const cachedUri = getBoundedCacheEntry(photoThumbnailCache, dp.id);
                    if (cachedUri !== undefined) {
                        dp.thumbnailUri = cachedUri;
                    }
                }
                if (!dp.thumbnailUri) hasMissing = true;
            }
            if (!hasMissing || cached.displayPhotos.length > 0) {
                setBoundedCacheEntry(persistentClusterCache, spatialKey, cached, kMaxPersistentClusterCache);
                return cached.displayPhotos;
            }
        }
        const withThumb = [];
        const withoutThumb = [];
        for (let i = 0; i < cluster.photos.length; ++i) {
            const p = cluster.photos[i];
            if (p.thumbnailUri && p.thumbnailUri.length > 0) {
                withThumb.push(p);
            } else {
                withoutThumb.push(p);
            }
        }
        withThumb.sort(function (a, b) { return b.id - a.id; });
        withoutThumb.sort(function (a, b) { return b.id - a.id; });
        const selected = withThumb.concat(withoutThumb).slice(0, 4);
        setBoundedCacheEntry(persistentClusterCache, spatialKey, {
            displayPhotos: selected,
            maxPhotoId: maxPhotoId,
            photoCount: cluster.photos.length,
            latitude: cluster.latitude,
            longitude: cluster.longitude
        }, kMaxPersistentClusterCache);
        return selected;
    }

    function createPhotoMarker(cluster, displayPhotos) {
        const button = document.createElement("button");
        button.className = "photo-marker";
        button.type = "button";
        button.title = clusterTitle(cluster);
        if (!displayPhotos) displayPhotos = getClusterDisplayPhotos(cluster);

        const thumbs = displayPhotos.map(function (photo, index) {
            const uri = photo.thumbnailUri || "";
            const cls = `thumb-slot thumb-${index + 1}`;
            if (!uri) {
                return `<span class="${cls} thumb-empty" data-photo-id="${photo.id}"></span>`;
            }
            return `<img class="${cls}" data-photo-id="${photo.id}" src="${escapeAttr(uri)}" alt="">`;
        }).join("");

        button.innerHTML =
            `<span class="thumb-stack">${thumbs}` +
            `<span class="photo-count">${cluster.photos.length}</span>` +
            `</span>`;

        button.addEventListener("click", function () {
            postClusterClick(cluster);
        });

        return button;
    }

    function postClusterClick(cluster) {
        postMessage({
            type: "locationClick",
            name: clusterTitle(cluster),
            latitude: cluster.latitude,
            longitude: cluster.longitude,
            count: cluster.photos.length,
            bounds: {
                minLatitude: cluster.minLatitude,
                maxLatitude: cluster.maxLatitude,
                minLongitude: cluster.minLongitude,
                maxLongitude: cluster.maxLongitude
            }
        });
    }

    function clearMarkers() {
        while (markerInstances.length > 0) {
            markerInstances.pop().remove();
        }
    }

    function renderClusters() {
        if (!active || photos.length === 0) {
            return;
        }

        const bounds = map.getBounds();
        const key = [photoRevision, map.getZoom(), bounds.getWest(), bounds.getSouth(), bounds.getEast(), bounds.getNorth()]
            .map(function (value) { return Number(value).toFixed(6); }).join(":");
        if (key === lastRenderKey) return;
        lastRenderKey = key;
        clearMarkers();

        const neededThumbnailIds = [];
        groupVisiblePhotos().forEach(function (cluster) {
            const displayPhotos = getClusterDisplayPhotos(cluster);
            displayPhotos.forEach(function (photo) {
                if ((!photo.thumbnailUri || photo.thumbnailUri.length === 0) &&
                    neededThumbnailIds.indexOf(photo.id) < 0 &&
                    neededThumbnailIds.length < 24) {
                    neededThumbnailIds.push(photo.id);
                }
            });
            const marker = new maplibregl.Marker({
                element: createPhotoMarker(cluster, displayPhotos),
                className: "photo-map-marker",
                anchor: "center"
            })
                .setLngLat([cluster.longitude, cluster.latitude])
                .addTo(map);

            markerInstances.push(marker);
        });
        if (neededThumbnailIds.length > 0) {
            postMessage({
                type: "requestClusterThumbnails",
                photoIds: neededThumbnailIds
            });
        }
    }

    function scheduleRenderClusters(delay) {
        if (!active || photos.length === 0 || renderTimer !== null) {
            return;
        }

        renderTimer = window.setTimeout(function () {
            renderTimer = null;
            renderClusters();
        }, delay || 0);
    }

    function invalidateViewport() {
        if (!active) return;
        if (viewportTimer !== null) window.clearTimeout(viewportTimer);
        viewportTimer = null;
        viewportInvalidated = true;
        ++viewportRequestId;
        postMessage({ type: "viewportMoving", requestId: viewportRequestId });
    }

    function requestViewport(force) {
        if (!active) return;
        const bounds = map.getBounds();
        const center = map.getCenter();
        const coordinates = [bounds.getSouth(), bounds.getNorth(), bounds.getWest(), bounds.getEast(),
            center.lat, center.lng, map.getZoom()];
        if (!coordinates.every(Number.isFinite)) return;
        const key = coordinates.map(function (value) { return value.toFixed(5); }).join(":");
        if (!force && !viewportInvalidated && key === lastViewportKey) return;
        if (!viewportInvalidated) invalidateViewport();
        if (viewportTimer !== null) window.clearTimeout(viewportTimer);
        const id = viewportRequestId;
        viewportTimer = window.setTimeout(function () {
            viewportTimer = null;
            if (!active || id !== viewportRequestId) return;
            lastViewportKey = key;
            viewportInvalidated = false;
            postMessage({ type: "viewportChanged", requestId: id,
                latitude: center.lat, longitude: center.lng,
                zoom: Math.max(0, Math.min(24, coordinates[6])),
                bounds: { minLatitude: coordinates[0], maxLatitude: coordinates[1],
                    minLongitude: coordinates[2], maxLongitude: coordinates[3] } });
        }, force ? 0 : 180);
    }

    function fitBoundsAndRefresh(bounds, options) {
        if (viewportTimer !== null) {
            window.clearTimeout(viewportTimer);
            viewportTimer = null;
        }
        forceNextViewport = true;
        map.fitBounds(bounds, options);
        if (!isMapMoving && forceNextViewport) {
            forceNextViewport = false;
            requestViewport(true);
        }
    }

    window.setMapOverview = function (overview) {
        if (!active) return;
        if (overview && (overview.count > 0 || overview.forceFit)) {
            emptyFilterMessage = "";
        }
        const shouldFit = !hasFitInitialBounds || (overview && overview.forceFit);
        if (shouldFit && overview && Array.isArray(overview.bounds) && overview.bounds.length === 4 &&
            overview.bounds.every(Number.isFinite)) {
            hasFitInitialBounds = true;
            fitBoundsAndRefresh(
                [[overview.bounds[0], overview.bounds[1]], [overview.bounds[2], overview.bounds[3]]],
                { padding: 80, maxZoom: Math.min(13, map.getMaxZoom()), duration: overview && overview.forceFit ? 250 : 0 }
            );
            return;
        }
        requestViewport(true);
    };

    window.fitCityBounds = function (bounds, hasMatches, emptyText, forceFit) {
        if (!active) return;
        if (viewportTimer !== null) {
            window.clearTimeout(viewportTimer);
            viewportTimer = null;
        }
        if (hasMatches) {
            emptyFilterMessage = "";
            emptyState.style.display = "none";
            const shouldFit = forceFit !== false;
            if (shouldFit && Array.isArray(bounds) && bounds.length === 4 && bounds.every(Number.isFinite)) {
                hasFitInitialBounds = true;
                fitBoundsAndRefresh(
                    [[bounds[0], bounds[1]], [bounds[2], bounds[3]]],
                    { padding: 80, maxZoom: Math.min(13, map.getMaxZoom()), duration: 250 }
                );
                return;
            }
            requestViewport(true);
            return;
        }

        forceNextViewport = false;
        if (renderTimer !== null) {
            window.clearTimeout(renderTimer);
            renderTimer = null;
        }
        ++viewportRequestId;
        viewportInvalidated = false;
        photos = [];
        ++photoRevision;
        lastRenderKey = "";
        clearMarkers();
        if (coverageState) {
            coverageState.textContent = "";
            coverageState.style.display = "none";
        }
        emptyFilterMessage = (typeof emptyText === "string" && emptyText.length > 0)
            ? emptyText
            : tr("当前图库中暂无该城市定位照片", "No geotagged photos for this city");
        emptyState.textContent = emptyFilterMessage;
        emptyState.style.display = "block";
    };

    window.setViewportLocations = function (response) {
        if (!active || !response || response.requestId !== viewportRequestId) return false;
        photos = toLocations(response.locations).filter(function (photo) {
            return Number.isFinite(photo.latitude) && Number.isFinite(photo.longitude) &&
                Math.abs(photo.latitude) <= 90 && Math.abs(photo.longitude) <= 180;
        });
        photos.forEach(function (photo) {
            if (!photo.thumbnailUri) {
                const cachedUri = getBoundedCacheEntry(photoThumbnailCache, photo.id);
                if (cachedUri !== undefined) {
                    photo.thumbnailUri = cachedUri;
                }
            } else {
                setBoundedCacheEntry(photoThumbnailCache, photo.id, photo.thumbnailUri, kMaxPhotoThumbnailCache);
            }
        });
        ++photoRevision;
        clearMarkers();
        emptyState.textContent = emptyFilterMessage || tr("当前地图区域暂无照片", "No photos in this area");
        emptyState.style.display = photos.length ? "none" : "block";
        if (coverageState) {
            coverageState.textContent = response.truncated
                ? tr("已展示中心附近最多 5,000 张照片，放大视野可查看更多", "Showing up to 5,000 photos near the center. Zoom in to see more.") : "";
            coverageState.style.display = response.truncated ? "block" : "none";
        }
        scheduleRenderClusters(0);
        return true;
    };

    window.mapRequestFailed = function (id) {
        if (!active || (id !== 0 && id !== viewportRequestId)) return;
        if (coverageState) {
            coverageState.textContent = tr("无法加载该区域照片，移动地图以重试", "Could not load photos in this area. Move the map to retry.");
            coverageState.style.display = "block";
        }
        if (id === 0) requestViewport(true);
    };

    window.setMapActive = function (value) {
        active = !!value;
        if (viewportTimer !== null) window.clearTimeout(viewportTimer);
        if (renderTimer !== null) window.clearTimeout(renderTimer);
        viewportTimer = renderTimer = null;
        if (!active) forceNextViewport = false;
        if (active && mapConfigFailed && requestedMapConfig) applyMapConfig(requestedMapConfig);
        if (active) requestViewport(true);
    };

    window.setMapThumbnail = function (id, uri) {
        if (!active) return;
        setBoundedCacheEntry(photoThumbnailCache, id, uri, kMaxPhotoThumbnailCache);
        let changed = false;
        photos.forEach(function (photo) {
            if (photo.id === id && photo.thumbnailUri !== uri) {
                photo.thumbnailUri = uri;
                changed = true;
            }
        });
        const emptySlots = document.querySelectorAll(`.thumb-empty[data-photo-id="${id}"]`);
        if (emptySlots && emptySlots.length > 0) {
            emptySlots.forEach(function (slot) {
                const img = document.createElement("img");
                img.className = slot.className.replace("thumb-empty", "").trim();
                img.setAttribute("data-photo-id", id);
                img.src = uri;
                img.alt = "";
                slot.replaceWith(img);
            });
        } else if (changed) {
            scheduleRenderClusters(0);
        }
        if (changed) ++photoRevision;
    };

    window.setMapTheme = function (theme) {
        const previous = currentTheme;
        const resolved = applyThemeTokens(theme);
        if (resolved === previous) {
            return resolved;
        }
        const sourceType = mapConfig && mapConfig.sourceType
            ? String(mapConfig.sourceType).toLowerCase()
            : "";
        if (!mapConfig || (!mapConfig.pmtilesUrl && !mapConfig.mbtilesUrl)) {
            map.setStyle(blankStyle(), { diff: false });
        } else if (sourceType !== "raster" && mapConfig.mbtilesUrl && !mapConfig.pmtilesUrl) {
            map.setStyle(styleForMbtiles(mapConfig), { diff: false });
        } else if (sourceType !== "raster" && mapConfig.pmtilesUrl) {
            applyMapConfig(Object.assign({}, mapConfig, { theme: resolved }));
        }
        return resolved;
    };

    window.setMapConfig = function (config) {
        return applyMapConfig(config);
    };

    window.setLocations = function (input) {
        photos = toLocations(input).filter(function (loc) {
            return Number.isFinite(loc.latitude) &&
                Number.isFinite(loc.longitude) &&
                Math.abs(loc.latitude) <= 90 &&
                Math.abs(loc.longitude) <= 180;
        });
        ++photoRevision;

        clearMarkers();
        emptyState.style.display = photos.length === 0 ? "block" : "none";

        if (photos.length > 0) {
            const bounds = new maplibregl.LngLatBounds();
            photos.forEach(function (photo) {
                bounds.extend([photo.longitude, photo.latitude]);
            });

            if (!hasFitInitialBounds) {
                hasFitInitialBounds = true;
                map.fitBounds(bounds, { padding: 80, maxZoom: 13, duration: 0 });
            }

            scheduleRenderClusters(0);
        } else {
            map.jumpTo({ center: defaultCenter, zoom: 3 });
        }
    };

    window.addMarkers = window.setLocations;

    window.openLocation = function (id, latitude, longitude) {
        postMessage({
            type: "locationClick",
            id: id,
            latitude: latitude,
            longitude: longitude,
            bounds: {
                minLatitude: latitude,
                maxLatitude: latitude,
                minLongitude: longitude,
                maxLongitude: longitude
            }
        });
    };

    window.flyToLocation = function (latitude, longitude, zoom) {
        map.easeTo({
            center: [longitude, latitude],
            zoom: Math.min(zoom || 14, map.getMaxZoom()),
            duration: 450
        });
    };

    window.getMapCacheSizes = function () {
        return {
            thumbnails: photoThumbnailCache.size,
            clusters: persistentClusterCache.size
        };
    };

    map.on("load", function () {
        if (mapConfig) {
            applyMapConfig(mapConfig);
        }
        postMessage({ type: "mapReady" });
        scheduleRenderClusters(0);
    });

    map.on("styledata", function () {
        scheduleRenderClusters(0);
    });

    map.on("idle", function () {
        scheduleRenderClusters(0);
    });

    map.on("moveend", function () {
        isMapMoving = false;
        scheduleRenderClusters(0);
        if (forceNextViewport) {
            forceNextViewport = false;
            requestViewport(true);
        } else {
            requestViewport(false);
        }
    });
    map.on("movestart", function () {
        isMapMoving = true;
        invalidateViewport();
    });
}());
