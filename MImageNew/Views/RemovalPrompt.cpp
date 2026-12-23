#include "pch.h"
#include "Core/Localization.h"
#include "RemovalPrompt.h"
#include "InteractionMotion.h"
#include "ThemeResourceHelper.h"
#include "Core/PhotoManager.h"
#include "Core/DiagnosticLog.h"
#include "Data/IndexRemoval.h"
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>

using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;

using mimage::i18n::Tr;

namespace winrt::MImageNew::implementation {
namespace {
uint64_t revision = 0; // Only accessed on the UI thread.
bool g_confirmDialogOpen = false; // Only accessed on the UI thread.
struct ScopedDialogGuard {
    bool& flag;
    ~ScopedDialogGuard() { flag = false; }
};
using Clock = std::chrono::steady_clock;
using Action = std::shared_ptr<mimage::data::IndexRemoval>;
using Changed = std::function<void(bool)>;
constexpr auto UndoPeriod = std::chrono::seconds(5);

void Dismiss(InfoBar const& bar) {
    bar.ActionButton(nullptr);
    if (auto host = bar.Parent().try_as<StackPanel>()) {
        uint32_t index{};
        if (host.Children().IndexOf(bar, index)) host.Children().RemoveAt(index);
    }
}

winrt::fire_and_forget Expire(InfoBar bar) {
    try {
        winrt::apartment_context ui;
        co_await winrt::resume_after(UndoPeriod);
        co_await ui;
        Dismiss(bar);
    } catch (winrt::hresult_error const&) {
        // Window closed while the notice was visible.
    }
}

void ShowNotice(hstring const& message, Action action = {}, Changed changed = {});

winrt::fire_and_forget Apply(Action action, Changed changed, bool undo) {
    try {
        winrt::apartment_context ui;
        co_await winrt::resume_background();
        const bool ok = action->Apply(undo);
        co_await ui;
        if (!ok) {
            ShowNotice(undo ? Tr(L"无法撤回，图库可能已发生变化", L"Could not undo. The library may have changed.") : Tr(L"移除失败，请刷新后重试", L"Removal failed. Refresh and try again."));
            co_return;
        }
        if (!undo) {
            const auto prefix = action->AlbumOnly() ? Tr(L"已从相册移出 ", L"Removed from album: ") : Tr(L"已从索引移除 ", L"Removed from library: ");
            ShowNotice(prefix + winrt::to_hstring(action->Ids().size()) + Tr(L" 项", action->Ids().size() == 1 ? L" item" : L" items"), action, changed);
        }
        ++revision;
        mimage::core::PhotoManager::Instance().PublishRemoval(action->Ids(), action->AlbumOnly(), undo);
        changed(undo);
    } catch (std::exception const& ex) {
        mimage::core::DiagnosticLog::Write("REMOVAL", ex.what());
    } catch (winrt::hresult_error const& ex) {
        mimage::core::DiagnosticLog::Write("REMOVAL", winrt::to_string(ex.message()));
    }
}

void ShowNotice(hstring const& message, Action action, Changed changed) {
    auto host = RemovalNoticeHost();
    if (!host || !host.XamlRoot()) return;
    InfoBar bar;
    bar.Title(message);
    bar.IsClosable(false);
    bar.IsIconVisible(!action);
    bar.Severity(action ? InfoBarSeverity::Informational : InfoBarSeverity::Error);
    Automation::AutomationProperties::SetLiveSetting(bar, Automation::Peers::AutomationLiveSetting::Polite);
    if (action) {
        Button undo;
        undo.Content(winrt::box_value(Tr(L"撤回", L"Undo")));
        ToolTipService::SetToolTip(undo, winrt::box_value(Tr(L"5 秒内撤回本次操作", L"Undo within 5 seconds")));
        undo.Click([weak = winrt::make_weak(bar), action, changed, until = Clock::now() + UndoPeriod]
                   (auto const&, auto const&) {
            if (auto notice = weak.get(); notice && notice.ActionButton()) {
                Dismiss(notice);
                if (Clock::now() < until) Apply(action, changed, true);
            }
        });
        bar.ActionButton(undo);
    }
    host.Children().Append(bar);
    bar.IsOpen(true);
    mimage::ui::FadeIn(bar, 120, 6);
    Expire(bar);
}

winrt::fire_and_forget Confirm(FrameworkElement anchor, Action action, Changed changed) {
    try {
        // A menu item loses its XamlRoot as its menu closes. Anchor on the tile or toolbar.
        if (!anchor.XamlRoot() || !anchor.IsLoaded()) co_return;
        const auto count = action->Ids().size();
        const bool album = action->AlbumOnly();
        const hstring verb = album ? Tr(L"移出", L"Remove") : Tr(L"移除", L"Remove");
        const hstring detail = album ? Tr(L"照片仍会保留在图库和其他相册中。", L"Photos will stay in the library and other albums.")
                                     : Tr(L"原文件会保留在磁盘上，照片将从图库和所有相册中移除。", L"Photos will be removed from the library and all albums. The original files will stay on disk.");
        if (count > 1) {
            if (g_confirmDialogOpen) co_return;
            g_confirmDialogOpen = true;
            ScopedDialogGuard dialogGuard{g_confirmDialogOpen};
            ContentDialog dialog;
            dialog.XamlRoot(anchor.XamlRoot());
            dialog.Title(winrt::box_value((album ? Tr(L"从相册移出 ", L"Remove from album: ") : Tr(L"从索引移除 ", L"Remove from library: ")) +
                winrt::to_hstring(count) + Tr(L" 个项目？", L" items?")));
            dialog.Content(winrt::box_value(detail));
            dialog.CloseButtonText(Tr(L"取消", L"Cancel"));
            dialog.PrimaryButtonText(verb);
            dialog.DefaultButton(ContentDialogButton::Close);
            if (co_await dialog.ShowAsync() == ContentDialogResult::Primary) Apply(action, changed, false);
            co_return;
        }

        Flyout popup;
        StackPanel body;
        body.Width(264);
        body.Spacing(12);
        TextBlock title, hint;
        title.Text(album ? Tr(L"从当前相册移出此项目？", L"Remove this item from the album?") : Tr(L"从索引移除此项目？", L"Remove this item from the library?"));
        title.FontSize(15);
        title.FontWeight({600});
        hint.Text(detail);
        hint.TextWrapping(TextWrapping::Wrap);
        body.Children().Append(title);
        body.Children().Append(hint);
        StackPanel buttons;
        buttons.Orientation(Orientation::Horizontal);
        buttons.HorizontalAlignment(HorizontalAlignment::Right);
        buttons.Spacing(8);
        Button cancel, accept;
        cancel.Content(winrt::box_value(Tr(L"取消", L"Cancel")));
        accept.Content(winrt::box_value(verb));
        if (auto danger = mimage::ui::LookupThemeBrush(anchor, L"EagleDangerBrush")) {
            accept.Foreground(danger);
            accept.BorderBrush(danger);
        }
        const auto weak = winrt::make_weak(popup);
        cancel.Click([weak](auto const&, auto const&) {
            if (auto flyout = weak.get()) flyout.Hide();
        });
        accept.Click([weak, action, changed](auto const& sender, auto const&) {
            if (auto flyout = weak.get()) {
                sender.template as<Button>().IsEnabled(false);
                flyout.Hide();
                Apply(action, changed, false);
            }
        });
        buttons.Children().Append(cancel);
        buttons.Children().Append(accept);
        body.Children().Append(buttons);
        popup.Content(body);
        popup.ShowAt(anchor);
    } catch (winrt::hresult_error const& ex) {
        mimage::core::DiagnosticLog::Write("REMOVAL", winrt::to_string(ex.message()));
        ShowNotice(Tr(L"无法打开确认窗口，请重试", L"Could not open the confirmation dialog. Try again."));
    }
}
} // namespace

uint64_t RemovalRevision() { return revision; }

void ClearRemovalNotices() {
    auto host = RemovalNoticeHost();
    if (!host) return;
    auto children = host.Children();
    for (uint32_t i = 0; i < children.Size(); ++i) {
        if (auto bar = children.GetAt(i).try_as<InfoBar>()) {
            bar.ActionButton(nullptr);
            bar.IsOpen(false);
        }
    }
    children.Clear();
}

void RequestRemoval(FrameworkElement const& anchor, std::vector<int64_t> ids,
                    int64_t albumId, Changed changed) {
    if (!anchor || ids.empty() || std::any_of(ids.begin(), ids.end(), [](auto id) { return id <= 0; })) return;
    auto action = std::make_shared<mimage::data::IndexRemoval>(std::move(ids), albumId);
    anchor.DispatcherQueue().TryEnqueue([anchor, action, changed = std::move(changed)] {
        Confirm(anchor, action, changed);
    });
}
} // namespace winrt::MImageNew::implementation
