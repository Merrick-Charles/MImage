param(
    [string]$Root = (Resolve-Path "$PSScriptRoot\..").Path
)

$ErrorActionPreference = 'Stop'
$checks = @(
    @{
        Path = 'MImageNew/Image/ThumbnailGenerator.h'
        Pattern = 'GeneratePreview'
        Message = 'P2 preview_1600 generator API is missing.'
    },
    @{
        Path = 'MImageNew/Views/PreviewPage.xaml.cpp'
        Pattern = 'SchedulePreviewTierLoad'
        Message = 'Preview page does not route first paint through preview tier.'
    },
    @{
        Path = 'MImageNew/Views/MapPage.xaml.cpp'
        Pattern = 'BuildPreviewCachePath'
        Message = 'Map page does not use preview tier for popup images.'
    },
    @{
        Path = 'MImageNew/Core/PhotoManager.h'
        Pattern = 'm_visibleFirstThumbMs'
        Message = 'P3 visible thumbnail timing metric is missing.'
    },
    @{
        Path = 'MImageNew/Core/PhotoManager.h'
        Pattern = 'm_dngPreviewFirstPaintMs'
        Message = 'P3 DNG/RAW preview timing metric is missing.'
    },
    @{
        Path = 'MImageNew/Image/SourceIoGate.h'
        Pattern = 'AverageWaitMs'
        Message = 'P3 I/O gate wait metric is missing.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.h'
        Pattern = 'TimelineLoadTarget'
        Message = 'Timeline bucket load target context is missing.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'bucketEnd - offset'
        Message = 'Timeline bucket jump loads are not bounded by bucket range.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'm_pendingTimelineLoadTarget'
        Message = 'Debounced timeline jumps do not preserve bucket context.'
    },
    @{
        Path = 'MImageNew/Data/ImageRepository.h'
        Pattern = 'GetImagesByTimelineBucket'
        Message = 'P1 timeline bucket data loader API is missing.'
    },
    @{
        Path = 'MImageNew/Core/PhotoManager.h'
        Pattern = 'GetImagesByTimelineBucket'
        Message = 'P1 PhotoManager timeline bucket loader facade is missing.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'GetImagesByTimelineBucket'
        Message = 'Timeline bucket jumps still route through global offset loading.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.h'
        Pattern = 'm_lastTimelineJumpLoadTick'
        Message = 'Large timeline jumps do not track leading-edge load throttling.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'scroll jump immediate load'
        Message = 'Large timeline jumps still wait only for trailing debounce.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'DisplaySourcePath fast path'
        Message = 'Grid first render still performs synchronous thumbnail freshness probes.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'render target before thumbnail schedule'
        Message = 'Timeline jump render is still blocked behind thumbnail scheduling.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'matchesImageId'
        Message = 'Thumbnail completion still only updates blank placeholders instead of rebinding by image id.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'RunImageDataLoad'
        Message = 'ImageGrid metadata loads still share the thumbnail TaskQueue workers.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'request->IsCancelled\(\)'
        Message = 'ImageGrid metadata loads do not reject cancelled requests.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'm_imageDataWorker.Submit'
        Message = 'ImageGrid metadata loads do not use the bounded latest-wins worker.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'm_groupImageByImageId'
        Message = 'Grouped thumbnail completion still scans the visual tree instead of using an imageId index.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'AnchorGroupedScrollToTimelineTarget'
        Message = 'Timeline jump loads do not re-anchor the ScrollViewer after rendering the target window.'
    }
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'm_timelineAnchor.Observe'
        Message = 'Timeline arrival does not verify actual target visibility.'
    }
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'm_timelineAnchor.version == version'
        Message = 'Queued timeline confirmation does not reject superseded same-generation jumps.'
    }
    @{
        Path = 'MImageNew/Core/TimelineNavigation.h'
        Pattern = 'MaxAttempts = 12'
        Message = 'Timeline target confirmation is not explicitly bounded.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'actual viewport thumbnail window'
        Message = 'ImageGrid does not restore thumbnail requests from the actual viewport.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'TransformToVisual\(viewport\)'
        Message = 'Thumbnail scheduling does not measure realized tile bounds.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'window == m_scheduledThumbnailWindow'
        Message = 'Repeated layout events can resubmit unchanged thumbnail windows.'
    },
    @{
        Path = 'MImageNew/Data/TimelineReadSession.h'
        Pattern = 'sqlite3_progress_handler'
        Message = 'Timeline SQL execution does not support cooperative cancellation.'
    },
    @{
        Path = 'MImageNew/Data/Database.cpp'
        Pattern = 'SQLITE_OPEN_READONLY \| SQLITE_OPEN_FULLMUTEX'
        Message = 'Timeline queries do not use an isolated readonly connection.'
    },
    @{
        Path = 'MImageNew/Task/LatestRequestWorker.h'
        Pattern = 'pending = \{ std::move\(request\)'
        Message = 'The loader does not replace superseded pending jobs.'
    },
    @{
        Path = 'MImageNew/Views/ImageGridPage.xaml.cpp'
        Pattern = 'm_resumeImageDataLoad'
        Message = 'A cached page cannot resume an interrupted query after navigation.'
    },
    @{
        Path = 'MImageNew/Core/PhotoManager.cpp'
        Pattern = 'ownerCancelled'
        Message = 'Live single-flight consumers can inherit a cancelled owner failure.'
    }
)

$failed = $false
foreach ($check in $checks) {
    $path = Join-Path $Root $check.Path
    if (!(Test-Path $path)) {
        Write-Error "Missing file: $($check.Path)"
        $failed = $true
        continue
    }
    $content = Get-Content -Raw $path
    if ($content -notmatch $check.Pattern) {
        Write-Error $check.Message
        $failed = $true
    }
}

if ($failed) {
    exit 1
}

Write-Host 'Scheduler plan verification passed.'
