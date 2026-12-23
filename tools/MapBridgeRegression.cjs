"use strict";
// Executes the real map.js in a VM with deterministic MapLibre/DOM adapters.
// No browser, network, WebView, image decoder, or user photo is accessed.
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const assert = require("node:assert/strict");
let checks = 0;
function check(value, message) { ++checks; assert.ok(value, message); }
const timers = new Map();
let nextTimer = 0;
function drain() {
    let count = 0;
    while (timers.size) {
        assert.ok(++count < 1000, "timer liveness bound");
        const [id, timer] = timers.entries().next().value;
        timers.delete(id);
        timer.callback();
    }
}
const elements = new Map();
const element = () => ({ style: {}, textContent: "", innerHTML: "", className: "", listeners: {},
    addEventListener(type, callback) { this.listeners[type] = callback; } });
const document = { documentElement: { dataset: {} }, getElementById(id) {
    if (!elements.has(id)) elements.set(id, element());
    return elements.get(id);
}, querySelectorAll() { return []; }, createElement: element };
let map;
let markersCreated = 0;
let markersRemoved = 0;
const renderedMarkerElements = [];
const messages = [];
const english = process.argv.includes("--english");
const emptyAreaMessage = english ? "No photos in this area" : "当前地图区域暂无照片";
const window = {
    location: { search: english ? "?lang=en" : "" },
    chrome: { webview: { postMessage(value) { messages.push(JSON.parse(value)); } } },
    setTimeout(callback, delay) { timers.set(++nextTimer, { callback, delay }); return nextTimer; },
    clearTimeout(id) { timers.delete(id); }
};
class Bounds {
    constructor(south = -80, north = 80, west = -180, east = 180) { Object.assign(this, {south,north,west,east}); }
    getSouth() { return this.south; } getNorth() { return this.north; }
    getWest() { return this.west; } getEast() { return this.east; }
    getCenter() { return { lat: (this.south + this.north) / 2, lng: (this.west + this.east) / 2 }; }
    contains([longitude, latitude]) { return latitude >= this.south && latitude <= this.north &&
        (this.west <= this.east ? longitude >= this.west && longitude <= this.east : longitude >= this.west || longitude <= this.east); }
    extend() {}
}
class MockMap {
    constructor(options) { map = this; this.options = options; this.events = new Map(); this.bounds = new Bounds();
        this.center = {lat: 0, lng: 0}; this.zoom = 3; this.maxZoom = 18; this.minZoom = 0; this.fits = 0; this.styles = [];
        this.deferMoveEnd = false; this.noopFitBounds = false; this.pendingFitBounds = null; }
    on(type, callback) { this.events.set(type, callback); }
    emit(type) { this.events.get(type)?.(); }
    addControl() {} setStyle(style) { this.styles.push(style); }
    setMaxZoom(value) { this.maxZoom = value; } getMaxZoom() { return this.maxZoom; }
    setMinZoom(value) { this.minZoom = value; }
    getBounds() { return this.bounds; } getCenter() { return this.center; } getZoom() { return this.zoom; }
    getContainer() { return { clientWidth: 800, clientHeight: 600 }; }
    project([longitude, latitude]) {
        let distance = longitude - this.center.lng;
        if (distance > 180) distance -= 360;
        if (distance < -180) distance += 360;
        return { x: 400 + distance * 4, y: 300 - (latitude - this.center.lat) * 4 };
    }
    fitBounds(bounds, options) {
        ++this.fits;
        this.lastFitBounds = bounds;
        this.lastFitOptions = options;
        if (this.noopFitBounds) {
            return;
        }
        if (this.deferMoveEnd) {
            this.pendingFitBounds = bounds;
            this.emit("movestart");
            return;
        }
        this.emit("movestart");
        this.emit("moveend");
    }
    flushMoveEnd() {
        if (Array.isArray(this.pendingFitBounds) && this.pendingFitBounds.length === 2) {
            const [[west, south], [east, north]] = this.pendingFitBounds;
            this.bounds = new Bounds(south, north, west, east);
            this.center = { lat: (south + north) / 2, lng: (west + east) / 2 };
            this.pendingFitBounds = null;
        }
        this.emit("moveend");
    }
    jumpTo(value) { this.center = {lat:value.center[1],lng:value.center[0]}; this.zoom = value.zoom; }
    easeTo(value) { this.lastEase = value; }
}
class Marker {
    constructor(options) { ++markersCreated; this.element = options.element; renderedMarkerElements.push(options.element); }
    setLngLat() { return this; } addTo() { return this; } remove() { ++markersRemoved; }
}
const maplibregl = { Map: MockMap, Marker, LngLatBounds: Bounds, NavigationControl: class {}, AttributionControl: class {}, addProtocol() {} };
vm.runInNewContext(fs.readFileSync(path.join(__dirname, "../MImageNew/Map/map.js"), "utf8"),
    { window, document, maplibregl, console, Number, Map, Array, Object, Math, String, JSON });

async function main() {
    check(document.documentElement.lang === (english ? "en" : "zh-CN"), "map follows the requested language");
    check(map.options.cancelPendingTileRequestsWhileZooming === true && map.options.maxTileCacheSize === 128,
        "existing engine cancels previous zoom tiles and bounds its cache");
    map.emit("load");
    check(messages.some(message => message.type === "mapReady"), "legacy native ready bridge retained");
    window.setMapOverview({ bounds: [-180,-80,180,80], count: 10000 });
    drain();
    let query = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(query && map.fits === 1, "real overview fits once then requests current viewport");
    const photos = [{ id:1, latitude:1, longitude:1, filename:"one.jpg", thumbnailUri:"" },
        { id:2, latitude:2, longitude:2, filename:"two.jpg", thumbnailUri:"" }];
    check(window.setViewportLocations({requestId:query.requestId, locations:photos, truncated:true}), "matching viewport accepted");
    drain();
    check(elements.get("coverage-state").style.display === "block", "5000 coverage limitation visible");
    const unchangedCreated = markersCreated;
    for (let index = 0; index < 100; ++index) { map.emit("idle"); map.emit("styledata"); }
    check(timers.size === 1, "idle/style bursts coalesce to one render");
    drain();
    check(markersCreated === unchangedCreated, "identical viewport/data does not rebuild markers");

    const oldId = query.requestId;
    const previousQueries = messages.filter(message => message.type === "viewportChanged").length;
    for (let index = 0; index < 100; ++index) {
        map.center = {lat:0,lng:index}; map.bounds = new Bounds(-5,5,index-5,index+5);
        map.emit("movestart"); map.emit("moveend");
    }
    check(messages.filter(message => message.type === "viewportChanged").length === previousQueries,
        "move burst does not flood native photo queries before debounce");
    check(!window.setViewportLocations({requestId:oldId, locations:photos}), "old response rejected immediately while moving");
    drain();
    query = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(messages.filter(message => message.type === "viewportChanged").length === previousQueries+1 && query.longitude === 99,
        "only final focused viewport reaches native query");
    check(window.setViewportLocations({requestId:query.requestId,locations:[],truncated:false}), "empty viewport accepted");
    drain();
    check(map.center.lng === 99 && map.fits === 1 && elements.get("empty-state").style.display === "block",
        "empty region preserves user camera and explains absence");

    map.center = {lat:1,lng:179}; map.bounds = new Bounds(-5,5,170,190); map.zoom = 100;
    map.emit("movestart"); map.emit("moveend"); drain();
    query = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(query.bounds.minLongitude === 170 && query.bounds.maxLongitude === 190 && query.zoom === 24,
        "unwrapped antimeridian endpoints preserved and bridge zoom finite bounded");
    window.setMapActive(false);
    const inactiveMessages = messages.length;
    map.emit("movestart"); map.emit("moveend"); map.emit("idle"); drain();
    check(messages.length === inactiveMessages && timers.size === 0, "unloaded map cancels timers and sends no new work");
    check(!window.setViewportLocations({requestId:query.requestId,locations:photos}), "unloaded map rejects completion");
    map.zoom = 10;
    window.setMapActive(true); drain();
    query = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(query.requestId > oldId, "resume generates new request identity");
    window.openLocation(7,1,179);
    const click = messages.at(-1);
    check(click.type === "locationClick" && click.id === 7 && click.bounds.minLongitude === 179,
        "existing cluster/preview location message retained");
    window.flyToLocation(1,179,50);
    check(map.lastEase.zoom === 18, "existing fly-to clamps to map precision limit");

    await window.setMapConfig({sourceType:"raster",mbtilesUrl:"https://mimage-tiles.local/mbtiles/{z}/{x}/{y}.png",maxzoom:0});
    check(map.styles.at(-1).sources["local-basemap"].maxzoom === 0 && map.maxZoom === 18 && map.minZoom === 0,
        "zero native zoom retained while photo overzoom remains available");
    // Out-of-order PM header resolution must not replace a newer map source.
    let resolveOld;
    const waiting = new Promise(resolve => { resolveOld = resolve; });
    window.pmtiles = { Protocol: class { constructor() { this.tile = () => {}; } },
        PMTiles: class { getHeader() { return waiting; } async getMetadata() { return {}; } },
        TileType:{Png:1,Jpeg:2,Webp:3,Avif:4} };
    const staleConfig = window.setMapConfig({pmtilesUrl:"https://mimage-tiles.local/pmtiles/old.pmtiles"});
    await window.setMapConfig({sourceType:"raster",mbtilesUrl:"https://mimage-tiles.local/mbtiles/new/{z}/{x}/{y}.png",maxzoom:8});
    resolveOld({minZoom:0,maxZoom:2,minLon:-10,minLat:-10,maxLon:10,maxLat:10,tileType:1});
    await staleConfig;
    check(map.styles.at(-1).sources["local-basemap"].tiles[0].includes("/new/"), "older PM metadata cannot overwrite latest source");

    // City filter fitCityBounds & emptyFilterMessage regression checks.
    check(typeof window.fitCityBounds === "function", "fitCityBounds bridge function is exposed");
    map.emit("movestart");
    map.emit("moveend");
    check(timers.size > 0, "pending viewport timer exists before fitCityBounds");
    const fitsBeforeCity = map.fits;
    const queriesBeforeCity = messages.filter(message => message.type === "viewportChanged").length;
    window.fitCityBounds([113.8, 22.4, 114.6, 22.8], true);
    check(map.fits === fitsBeforeCity + 1, "fitCityBounds with matches fits map bounds");
    check(JSON.stringify(map.lastFitBounds) === JSON.stringify([[113.8, 22.4], [114.6, 22.8]]),
        "fitCityBounds passes [minLon,minLat],[maxLon,maxLat] bounds to map.fitBounds");
    check(map.lastFitOptions && map.lastFitOptions.padding === 80 &&
        map.lastFitOptions.maxZoom === 13 && map.lastFitOptions.duration === 250,
        "fitCityBounds uses expected fitBounds options");
    check(elements.get("empty-state").style.display === "none", "fitCityBounds with matches hides empty state");
    drain();
    check(messages.filter(message => message.type === "viewportChanged").length === queriesBeforeCity + 1,
        "fitCityBounds with matches triggers forced viewport request");
    let cityQuery = messages.filter(message => message.type === "viewportChanged").at(-1);

    // Single-point city bounds also fit cleanly.
    const fitsBeforePoint = map.fits;
    window.fitCityBounds([114.1, 22.5, 114.1, 22.5], true);
    check(map.fits === fitsBeforePoint + 1 &&
        JSON.stringify(map.lastFitBounds) === JSON.stringify([[114.1, 22.5], [114.1, 22.5]]),
        "fitCityBounds handles single-point bounds cleanly");
    drain();
    cityQuery = messages.filter(message => message.type === "viewportChanged").at(-1);

    // Render markers so we can verify clearMarkers() when hasMatches === false.
    map.center = { lat: 1.5, lng: 1.5 };
    map.bounds = new Bounds(0, 3, 0, 3);
    const createdBeforeCityMarkers = markersCreated;
    check(window.setViewportLocations({ requestId: cityQuery.requestId, locations: photos, truncated: false }),
        "city viewport photos accepted");
    drain();
    check(markersCreated > createdBeforeCityMarkers, "city markers rendered before empty-match test");

    // Empty city match: cancels timer, bumps viewportRequestId, clears markers, shows default empty text.
    const removedBeforeEmpty = markersRemoved;
    const staleCityRequestId = cityQuery.requestId;
    map.emit("movestart");
    map.emit("moveend");
    check(timers.size > 0, "pending timer armed before empty fitCityBounds");
    window.fitCityBounds([], false);
    check(timers.size === 0, "empty fitCityBounds cancels pending viewport timer");
    check(markersRemoved > removedBeforeEmpty, "empty fitCityBounds clears active markers");
    check(!window.setViewportLocations({ requestId: staleCityRequestId, locations: photos }),
        "empty fitCityBounds invalidates stale in-flight viewport response");
    check(elements.get("empty-state").style.display === "block" &&
        elements.get("empty-state").textContent === (english ? "No geotagged photos for this city" : "当前图库中暂无该城市定位照片"),
        "empty fitCityBounds shows default Chinese empty-city message");

    // Custom emptyText is preserved even if subsequent empty viewport arrives.
    const customEmptyText = "当前图库中暂无“火星”相关定位照片";
    window.fitCityBounds([], false, customEmptyText);
    check(elements.get("empty-state").style.display === "block" &&
        elements.get("empty-state").textContent === customEmptyText,
        "empty fitCityBounds uses custom emptyText when provided");
    map.center = { lat: 23, lng: 114 };
    map.bounds = new Bounds(22, 24, 113, 115);
    map.emit("movestart");
    map.emit("moveend");
    drain();
    const emptyPanQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({ requestId: emptyPanQuery.requestId, locations: [], truncated: false }),
        "empty viewport response accepted after pan");
    drain();
    check(elements.get("empty-state").style.display === "block" &&
        elements.get("empty-state").textContent === customEmptyText,
        "setViewportLocations preserves active emptyFilterMessage when locations are empty");

    // Clearing emptyFilterMessage via fitCityBounds(..., true).
    window.fitCityBounds([113.8, 22.4, 114.6, 22.8], true);
    drain();
    const clearedByFitQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({ requestId: clearedByFitQuery.requestId, locations: [], truncated: false }),
        "viewport accepted after fitCityBounds clears emptyFilterMessage");
    drain();
    check(elements.get("empty-state").textContent === emptyAreaMessage,
        "fitCityBounds with matches clears emptyFilterMessage back to default area message");

    // Clearing emptyFilterMessage via setMapOverview with count > 0 and checking count === 0 behavior.
    window.fitCityBounds([], false, customEmptyText);
    const fitsBeforeZeroOverview = map.fits;
    window.setMapOverview({ bounds: [], count: 0 });
    check(map.fits === fitsBeforeZeroOverview, "setMapOverview with count=0 does not refit");
    drain();
    const zeroOverviewQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({ requestId: zeroOverviewQuery.requestId, locations: [], truncated: false }),
        "viewport after count=0 overview accepted");
    drain();
    check(elements.get("empty-state").textContent === customEmptyText,
        "setMapOverview with count=0 without forceFit preserves emptyFilterMessage");

    const fitsBeforeResetOverview = map.fits;
    window.setMapOverview({ bounds: [-180, -80, 180, 80], count: 42, forceFit: true });
    check(map.fits === fitsBeforeResetOverview + 1, "setMapOverview with forceFit refits to full bounds");
    drain();
    const resetOverviewQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({ requestId: resetOverviewQuery.requestId, locations: [], truncated: false }),
        "viewport after reset overview accepted");
    drain();
    check(elements.get("empty-state").textContent === emptyAreaMessage,
        "setMapOverview with count > 0 clears emptyFilterMessage");

    // forceFit=false on fitCityBounds refreshes viewport without calling map.fitBounds.
    window.fitCityBounds([], false, customEmptyText);
    const fitsBeforeNoForce = map.fits;
    const queriesBeforeNoForce = messages.filter(message => message.type === "viewportChanged").length;
    window.fitCityBounds([113.8, 22.4, 114.6, 22.8], true, "", false);
    check(map.fits === fitsBeforeNoForce, "fitCityBounds with forceFit=false does not call fitBounds");
    check(elements.get("empty-state").style.display === "none", "fitCityBounds with forceFit=false hides empty state");
    drain();
    check(messages.filter(message => message.type === "viewportChanged").length === queriesBeforeNoForce + 1,
        "fitCityBounds with forceFit=false still triggers forced viewport request");
    const noForceQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({ requestId: noForceQuery.requestId, locations: [], truncated: false }),
        "viewport accepted after forceFit=false clears emptyFilterMessage");
    drain();
    check(elements.get("empty-state").textContent === emptyAreaMessage,
        "fitCityBounds with forceFit=false clears emptyFilterMessage");

    // Async animated fitBounds (deferMoveEnd=true): 0 stale pre-animation queries, 1 immediate post-moveend query on new bounds.
    map.deferMoveEnd = true;
    map.center = { lat: 10, lng: 20 };
    map.bounds = new Bounds(9, 11, 19, 21);
    const queriesBeforeAnim = messages.filter(message => message.type === "viewportChanged").length;
    const fitsBeforeAnim = map.fits;
    window.fitCityBounds([113.8, 22.4, 114.6, 22.8], true, "", true);
    check(map.fits === fitsBeforeAnim + 1, "animated fitCityBounds invokes map.fitBounds");
    drain();
    check(messages.filter(message => message.type === "viewportChanged").length === queriesBeforeAnim,
        "animated fitCityBounds sends 0 viewportChanged requests before moveend");
    map.flushMoveEnd();
    const immediateTimersAfterMoveEnd = Array.from(timers.values()).filter(timer => timer.delay === 0);
    check(immediateTimersAfterMoveEnd.length === 1,
        "moveend after fitCityBounds schedules immediate (0ms) viewport refresh");
    drain();
    const animQueries = messages.filter(message => message.type === "viewportChanged");
    check(animQueries.length === queriesBeforeAnim + 1,
        "animated fitCityBounds sends exactly 1 viewportChanged after moveend");
    const animQuery = animQueries.at(-1);
    check(animQuery.bounds.minLongitude === 113.8 && animQuery.bounds.maxLongitude === 114.6 &&
        animQuery.bounds.minLatitude === 22.4 && animQuery.bounds.maxLatitude === 22.8,
        "animated fitCityBounds queries the new post-animation target bounds");

    // Async animated setMapOverview(forceFit=true) also waits for moveend before querying new bounds.
    const queriesBeforeOverviewAnim = messages.filter(message => message.type === "viewportChanged").length;
    window.setMapOverview({ bounds: [100, 30, 102, 32], count: 10, forceFit: true });
    drain();
    check(messages.filter(message => message.type === "viewportChanged").length === queriesBeforeOverviewAnim,
        "animated setMapOverview sends 0 viewportChanged requests before moveend");
    map.flushMoveEnd();
    drain();
    const overviewAnimQueries = messages.filter(message => message.type === "viewportChanged");
    check(overviewAnimQueries.length === queriesBeforeOverviewAnim + 1 &&
        overviewAnimQueries.at(-1).bounds.minLongitude === 100 &&
        overviewAnimQueries.at(-1).bounds.maxLatitude === 32,
        "animated setMapOverview sends exactly 1 viewportChanged with new bounds on moveend");
    map.deferMoveEnd = false;

    // No-op fitBounds (emits neither movestart nor moveend) still triggers exactly 1 immediate viewport request.
    map.noopFitBounds = true;
    const queriesBeforeNoop = messages.filter(message => message.type === "viewportChanged").length;
    const fitsBeforeNoop = map.fits;
    window.fitCityBounds([100, 30, 102, 32], true, "", true);
    check(map.fits === fitsBeforeNoop + 1, "no-op fitCityBounds calls fitBounds");
    const noopImmediateTimers = Array.from(timers.values()).filter(timer => timer.delay === 0);
    check(noopImmediateTimers.length === 1, "no-op fitBounds schedules immediate (0ms) viewport refresh");
    drain();
    check(messages.filter(message => message.type === "viewportChanged").length === queriesBeforeNoop + 1,
        "no-op fitBounds sends exactly 1 viewportChanged request");
    map.noopFitBounds = false;

    // Dark/Light map theme switching updates dataset.theme and blank/vector styles while keeping raster tiles intact.
    await window.setMapConfig({});
    const stylesBeforeTheme = map.styles.length;
    check(window.setMapTheme("dark") === "dark", "setMapTheme switches to dark");
    check(document.documentElement.dataset.theme === "dark", "documentElement dataset.theme tracks dark");
    check(map.styles.length === stylesBeforeTheme + 1 &&
        map.styles.at(-1).layers[0].paint["background-color"] === "#18191c",
        "blank style updates canvas color to dark theme");
    check(window.setMapTheme("light") === "light", "setMapTheme switches back to light");
    check(document.documentElement.dataset.theme === "light", "documentElement dataset.theme tracks light");
    check(map.styles.at(-1).layers[0].paint["background-color"] === "#eef0ed",
        "blank style restores canvas color to light theme");

    await window.setMapConfig({
        sourceType: "vector",
        mbtilesUrl: "https://mimage-tiles.local/mbtiles/{z}/{x}/{y}.pbf"
    });
    const vectorStylesBeforeTheme = map.styles.length;
    check(window.setMapTheme("dark") === "dark", "vector map switches to dark");
    check(map.styles.length === vectorStylesBeforeTheme + 1 &&
        map.styles.at(-1).layers[0].paint["background-color"] === "#18191c",
        "vector style updates canvas background to dark theme");
    check(window.setMapTheme("light") === "light", "vector map switches back to light");

    await window.setMapConfig({
        source: "mbtiles",
        sourceType: "raster",
        mbtilesUrl: "https://mimage-tiles.local/mbtiles/{z}/{x}/{y}.png"
    });
    const rasterStylesBeforeTheme = map.styles.length;
    check(window.setMapTheme("dark") === "dark", "raster map accepts setMapTheme");
    check(document.documentElement.dataset.theme === "dark", "raster map still updates DOM theme attribute");
    check(map.styles.length === rasterStylesBeforeTheme, "raster map does not clobber raster tile style");

    window.pmtiles = {
        Protocol: class { constructor() { this.tile = () => {}; } },
        PMTiles: class {
            getHeader() {
                return Promise.resolve({ minZoom: 0, maxZoom: 6, minLon: -10, minLat: -10, maxLon: 10, maxLat: 10, tileType: 1 });
            }
            async getMetadata() { return {}; }
        },
        TileType: { Png: 1, Jpeg: 2, Webp: 3, Avif: 4 }
    };
    window.setMapTheme("light");
    await window.setMapConfig({ pmtilesUrl: "https://mimage-tiles.local/pmtiles/satellite.pmtiles" });
    const rasterPmtilesStylesBefore = map.styles.length;
    check(window.setMapTheme("dark") === "dark", "raster PMTiles accepts setMapTheme");
    check(document.documentElement.dataset.theme === "dark", "raster PMTiles updates DOM theme attribute");
    check(map.styles.length === rasterPmtilesStylesBefore, "raster PMTiles does not clobber raster tile style");

    // Bounded photoThumbnailCache and persistentClusterCache LRU regression checks.
    check(typeof window.getMapCacheSizes === "function", "getMapCacheSizes diagnostic accessor is exposed");
    map.zoom = 18;
    map.center = { lat: 0, lng: 0 };
    map.bounds = new Bounds(-80, 80, -180, 180);
    window.setMapActive(true);
    drain();
    const thumbSeedCount = 4200;
    for (let id = 1; id <= thumbSeedCount; ++id) {
        window.setMapThumbnail(id, `https://mimage-thumbnails.local/${id}.jpg`);
    }
    check(window.getMapCacheSizes().thumbnails === 4096,
        "photoThumbnailCache enforces 4096-entry LRU cap");

    renderedMarkerElements.length = 0;
    map.emit("movestart");
    map.emit("moveend");
    drain();
    const evictionCheckQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({
        requestId: evictionCheckQuery.requestId,
        locations: [
            { id: 1, latitude: -20, longitude: -40, filename: "evicted.jpg", thumbnailUri: "" },
            { id: thumbSeedCount, latitude: 20, longitude: 40, filename: "retained.jpg", thumbnailUri: "" }
        ],
        truncated: false
    }), "cache eviction check viewport accepted");
    drain();
    const evictedMarker = renderedMarkerElements.find(el => el.innerHTML.includes(`data-photo-id="1"`));
    const retainedMarker = renderedMarkerElements.find(el => el.innerHTML.includes(`data-photo-id="${thumbSeedCount}"`));
    check(evictedMarker && evictedMarker.innerHTML.includes("thumb-empty"),
        "oldest photoThumbnailCache entry was evicted past 4096 cap");
    check(retainedMarker && retainedMarker.innerHTML.includes(`/${thumbSeedCount}.jpg`),
        "most recent photoThumbnailCache entry was retained inside cap");

    // Verify access-order LRU promotion on photoThumbnailCache reads.
    for (let id = 1; id <= 4096; ++id) {
        window.setMapThumbnail(id, `https://mimage-thumbnails.local/lru-${id}.jpg`);
    }
    renderedMarkerElements.length = 0;
    map.emit("movestart");
    map.emit("moveend");
    drain();
    const lruTouchQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({
        requestId: lruTouchQuery.requestId,
        locations: [
            { id: 1, latitude: -15, longitude: -15, filename: "promote-one.jpg", thumbnailUri: "" }
        ],
        truncated: false
    }), "LRU read-promotion viewport accepted");
    drain();
    window.setMapThumbnail(4097, "https://mimage-thumbnails.local/lru-4097.jpg");
    check(window.getMapCacheSizes().thumbnails === 4096,
        "photoThumbnailCache stays capped at 4096 after insert beyond promoted LRU");
    renderedMarkerElements.length = 0;
    map.emit("movestart");
    map.emit("moveend");
    drain();
    const lruVerifyQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
    check(window.setViewportLocations({
        requestId: lruVerifyQuery.requestId,
        locations: [
            { id: 1, latitude: -25, longitude: -25, filename: "retained-one.jpg", thumbnailUri: "" },
            { id: 2, latitude: 25, longitude: 25, filename: "evicted-two.jpg", thumbnailUri: "" }
        ],
        truncated: false
    }), "LRU promotion verification viewport accepted");
    drain();
    const promotedOneMarker = renderedMarkerElements.find(el => el.innerHTML.includes(`data-photo-id="1"`));
    const evictedTwoMarker = renderedMarkerElements.find(el => el.innerHTML.includes(`data-photo-id="2"`));
    check(promotedOneMarker && promotedOneMarker.innerHTML.includes("/lru-1.jpg"),
        "photoThumbnailCache promoted read entry past eviction of untouched id=2");
    check(evictedTwoMarker && evictedTwoMarker.innerHTML.includes("thumb-empty"),
        "untouched oldest photoThumbnailCache entry id=2 was evicted after id=1 read hit");

    // Drive > 1024 distinct spatial keys into persistentClusterCache across viewport renders.
    for (let wave = 0; wave < 10; ++wave) {
        const wavePhotos = [];
        const offset = wave * 0.002;
        let nextId = 10000 + wave * 200;
        for (let lon = -91; lon <= 91; lon += 14) {
            for (let lat = -65; lat <= 65; lat += 14) {
                wavePhotos.push({
                    id: ++nextId,
                    latitude: lat + offset,
                    longitude: lon + offset,
                    filename: `c-${nextId}.jpg`,
                    thumbnailUri: `https://mimage-thumbnails.local/${nextId}.jpg`
                });
            }
        }
        map.emit("movestart");
        map.emit("moveend");
        drain();
        const waveQuery = messages.filter(message => message.type === "viewportChanged").at(-1);
        check(window.setViewportLocations({
            requestId: waveQuery.requestId,
            locations: wavePhotos,
            truncated: false
        }), `cluster wave ${wave} accepted`);
        drain();
    }
    check(window.getMapCacheSizes().clusters === 1024,
        "persistentClusterCache enforces 1024-entry LRU cap");

    console.log(`PASS MapBridgeRegression checks=${checks} moveBurst=100 idleBurst=200 markersCreated=${markersCreated} markersRemoved=${markersRemoved}`);
}
main().catch(error => { console.error(error); process.exitCode = 1; });
