#include "Core/TimelineNavigation.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>

using namespace mimage::core::timeline;
namespace {
size_t checks = 0;
void Check(bool condition, const char* message) {
    ++checks;
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
void CheckLayout(const std::vector<Element>& elements, int count, double height, bool ascending) {
    for (size_t i = 0; i < elements.size(); ++i) {
        const auto& e = elements[i];
        Check(e.index >= 0 && e.index < count, "label carries a collection index");
        Check(e.top >= 0 && e.bottom <= height && e.bottom > e.top, "element within track");
        Check(e.label || e.bottom - e.top == 3, "month changes are three-DIP ticks");
        if (!i) continue;
        const auto& previous = elements[i - 1];
        if (!(ascending ? e.bottom + 12 <= previous.top : previous.bottom + 12 <= e.top))
            std::cerr << "geometry asc=" << ascending << " height=" << height << " previous=" << previous.text
                << " [" << previous.top << "," << previous.bottom << "] next=" << e.text << " [" << e.top << "," << e.bottom << "]\n";
        Check(ascending ? e.bottom + 12 <= previous.top : previous.bottom + 12 <= e.top,
            "retained elements do not overlap and have twelve-DIP clearance");
    }
}
}

int main() {
    // Real log: user scrolls upward, but the approximate index remains 6938.
    // Prefix loading must be based on actual geometry even while that tile is
    // visible, instead of sending it through the target-reach snap-back loop.
    Check(NeedsPreviousWindow(6938, 300, 472, true), "upward scroll preloads preceding photos while last tile is visible");
    Check(NeedsPreviousWindow(6938, 700, 472, true), "upward whitespace loads prefix instead of re-anchoring 6938");
    Check(!NeedsPreviousWindow(6938, 700, 472, false), "downward scrolling does not start a prefix read");
    Check(!NeedsPreviousWindow(0, 300, 472, true), "collection start never requests a negative page");
    Check(!NeedsPreviousWindow(6938, -901, 472, true), "do not prefetch before reaching the leading margin");
    Check(!NeedsPreviousWindow(6938, 200000, 472, true), "distant scrollbar jumps use target loading");
    auto prefix = PreviousWindow(6938, 6939);
    Check(prefix.first==6842 && prefix.count==97, "sparse final month gets a full preceding page plus overlap");
    Check(ContainsIndex(6938,prefix.first,prefix.count), "final photo is retained as viewport anchor");
    prefix=PreviousWindow(6842,6939);
    Check(prefix.first==6746 && prefix.count==192 && ContainsIndex(6842,prefix.first,prefix.count),
        "second backward page remains bounded and overlaps the leading photo");
    Check(PreviousWindow(1,6939).first==0 && PreviousWindow(1,6939).count==192, "near-start prefix clamps to zero");
    Check(PreviousWindow(0,6939).count==0 && PreviousWindow(6939,6939).count==0, "invalid prefix boundaries");
    Check(PreserveViewportOffset(1000,500,100,5000)==1400, "reflow displacement is compensated");
    Check(PreserveViewportOffset(1000,900,700,5000)==1200, "off-screen anchor remains off-screen instead of snapping into view");
    Check(PreserveViewportOffset(100,0,500,5000)==0, "offset clamps at collection start");
    // Use real River geometry to conserve the same photo's screen position
    // across prepends at several widths and both scrolling directions.
    for (double width : {320.0, 768.0, 1440.0}) {
        std::vector<double> ratios(97,0.75);
        const auto layout=mimage::core::gallery::BuildRiverLayout(ratios,width);
        for (double screenTop : {-40.0, 200.0, 700.0}) {
            const double oldOffset=1000000;
            const double newGlobalTop=990000+layout.tiles.back().y;
            const double compensated=PreserveViewportOffset(oldOffset,newGlobalTop-oldOffset,screenTop,2000000);
            Check(std::abs(newGlobalTop-compensated-screenTop)<1e-6,
                "prepend preserves the photo's exact screen coordinate including whitespace");
        }
    }
    // Replay actual 2013 sparse-month offsets from the application's log:
    // the old 192-item distance predicate misses every one of these loads.
    for (int target : {6937, 6936, 6934, 6932}) {
        Check(std::abs(target - 6938) <= 192, "reproduces old false negative");
        Check(NeedsWindowLoad(target, 6938, 1, false), "sparse March page must load requested month");
    }
    Check(!NeedsWindowLoad(6938, 6938, 1, false), "loaded last item can be re-anchored without another query");
    Check(!NeedsWindowLoad(6934, 6938, 1, true), "estimated global offset cannot evict an actually visible tile");
    Check(ContainsIndex(6934, 6933, 2) && !ContainsIndex(6935, 6933, 2), "June range is half open");
    Check(!ContainsIndex(-1, 0, 3) && !ContainsIndex(0, -1, 3) && !ContainsIndex(0, 0, 0), "invalid ranges");
    Check(NeedsWindowLoad(0, 0, 0, false), "empty window must load");
    Check(!NeedsWindowLoad(-1, 0, 0, false), "invalid target never loads");

    Check(TargetVisible(0, 200, 600), "tile fits at top");
    Check(TargetVisible(400, 200, 600), "tile fits at bottom");
    Check(!TargetVisible(-10, 200, 600) && !TargetVisible(401, 200, 600), "partially visible normal tile not reached");
    Check(TargetVisible(-0.5, 200, 600), "sub-DIP layout rounding tolerance");
    Check(TargetVisible(-400, 800, 600) && TargetVisible(500, 800, 600), "oversized target accepts intersection");
    Check(!TargetVisible(-800, 800, 600) && !TargetVisible(600, 800, 600), "oversized target must intersect");
    Check(!TargetVisible(0, 0, 600) && !TargetVisible(0, 200, 0), "unmeasured tile or viewport not reached");
    Check(!TargetVisible(std::numeric_limits<double>::quiet_NaN(), 200, 600), "nonfinite bounds not reached");
    TargetReach reach;
    reach.Begin(6938, 10);
    Check(reach.Observe(false, 0, 200, 600) == ReachResult::Pending, "accepted ChangeView without realization not success");
    Check(reach.Observe(true, 800, 200, 600) == ReachResult::Pending, "realization outside viewport not success");
    Check(reach.Observe(true, 24, 200, 600) == ReachResult::Reached && !reach.Active(), "delayed layout reaches real target");
    reach.Begin(6938, 11);
    for (int i = 1; i < TargetReach::MaxAttempts; ++i)
        Check(reach.Observe(false, 0, 0, 600) == ReachResult::Pending, "bounded asynchronous confirmation pending");
    Check(reach.Observe(false, 0, 0, 600) == ReachResult::Exhausted && !reach.Active(), "confirmation stops at twelve attempts");
    reach.Begin(6938, 12);
    const auto oldVersion = reach.version;
    reach.Begin(10, 12);
    Check(reach.version != oldVersion, "same-query-generation jump invalidates earlier queued confirmation");
    reach.Begin(10, 13);
    Check(reach.index == 10 && reach.generation == 13 && reach.attempts == 0, "latest jump replaces old target");
    reach.Cancel();
    Check(!reach.Active() && reach.Observe(true, 0, 20, 600) == ReachResult::Exhausted, "unload or user input cancels old jump");

    // Independently calculated Photos CIL examples. With 100 items/100 DIP,
    // the descending year boundary is at pixel 49, hence top=49-12=37.
    const std::array descending{DateBucket{"2024-12",0,50}, DateBucket{"2013-06",50,100}};
    auto elements = BuildElements(descending,100,100,12,false);
    Check(elements.size()==2 && elements[0].text=="2024" && elements[0].top==37 && elements[0].index==49,
        "descending primary label anchors to preceding year's last pixel");
    Check(elements[1].text=="2013" && elements[1].top==87 && elements[1].index==99,
        "descending final label uses final collection item");
    CheckLayout(elements,100,100,false);
    const std::array ascending{DateBucket{"2013-06",0,50}, DateBucket{"2024-12",50,100}};
    elements = BuildElements(ascending,100,100,12,true);
    Check(elements.size()==2 && elements[0].text=="2024" && elements[0].top==50 && elements[0].index==50,
        "ascending boundary uses next year's first pixel and reverse traversal");
    Check(elements[1].text=="2013" && elements[1].top==0 && elements[1].index==0,
        "ascending first label remains at start");
    CheckLayout(elements,100,100,true);
    const std::array months{DateBucket{"2013-06",0,50}, DateBucket{"2013-03",50,100}};
    elements = BuildElements(months,100,100,12,false);
    Check(elements.size()==2 && !elements[0].label && elements[0].top==46 && elements[0].secondary=="2013-06" &&
        elements[1].label && elements[1].text=="2013", "months emit a tick, not repeated or wrapped year text");
    CheckLayout(elements,100,100,false);
    // Absolute distance alone accepts [10,13] versus [0,26]: |26-10|=16.
    // The accessibility guard must preserve the year text and remove that tick.
    const std::array enlargedText{DateBucket{"2013-01",0,10}, DateBucket{"2013-02",10,100}};
    elements=BuildElements(enlargedText,100,100,26,true);
    Check(elements.size()==1 && elements[0].label && elements[0].top==0,
        "enlarged text cannot overlap early month tick despite absolute distance >=12");
    const std::array one{DateBucket{"2013-03",0,1}};
    elements=BuildElements(one,1,100,12,false);
    Check(elements.size()==1 && elements[0].top==87 && elements[0].index==0, "one-item year at last pixel");
    Check(BuildElements(one,1,8,12,false).empty(), "tiny hidden track produces no negative geometry");
    Check(BuildElements(one,0,100,12,false).empty() && BuildElements({},1,100,12,false).empty(), "empty data");
    const std::array unknown{DateBucket{"",0,1}};
    Check(BuildElements(unknown,1,100,12,false)[0].text=="未知", "unknown-date label preserved");

    std::mt19937 generator(20261024);
    for (int trial=0; trial<2000; ++trial) {
        std::vector<DateBucket> buckets;
        int count=0;
        const bool asc=(trial%2)==0;
        const int number=1+static_cast<int>(generator()%140);
        for (int i=0;i<number;++i) {
            const int date=asc?i:number-i-1;
            const int next=count+1+static_cast<int>(generator()%250);
            const auto key=std::to_string(2010+date/12)+"-"+(date%12<9?"0":"")+std::to_string(1+date%12);
            buckets.push_back({key,count,next}); count=next;
        }
        const double height=30+generator()%1200;
        const double textHeight=12+generator()%18;
        elements=BuildElements(buckets,count,height,textHeight,asc);
        Check(!elements.empty(), "nonempty valid track retains an endpoint");
        CheckLayout(elements,count,height,asc);
    }
    std::cout << "PASS TimelineNavigationRegression checks=" << checks << '\n';
}
