// TrajectoryResample 单元测试（2026-12-10 第八批·第二层）。
//
// 这组测试只碰纯函数 resample_trajectory —— 不发真实输入、不装钩子，所以可以在
// 任何环境跑（不受 dx/WGC/沙箱影响）。集成侧（playback_run 里真的补了点）另有
// 一条用例在 system_input_recorder_test.cpp 之外单独验证。

#include "gtest/gtest.h"

#include "../../libop/input/InputEvent.h"
#include "../../libop/input/TrajectoryResample.h"

#include <cmath>

using op::input::InputEvent;
using op::input::InputEventType;
using op::input::ResampleOptions;
using op::input::resample_trajectory;

namespace {

InputEvent move(double t, long x, long y) {
    InputEvent e;
    e.t = t;
    e.type = InputEventType::MouseMove;
    e.x = x;
    e.y = y;
    return e;
}

InputEvent button(double t, long x, long y) {
    InputEvent e;
    e.t = t;
    e.type = InputEventType::MouseButton;
    e.vk = 0x0201; // VK_LBUTTON 按下形态（这里只当作"非移动"标记）
    e.x = x;
    e.y = y;
    return e;
}

long count_moves(const std::vector<InputEvent> &v) {
    long n = 0;
    for (const auto &e : v)
        if (e.type == InputEventType::MouseMove)
            ++n;
    return n;
}

} // namespace

// 关掉补点时必须是原样副本：这是"开/关对拍"的基线，也保证老行为可复现。
TEST(TrajectoryResampleTest, DisabledReturnsInputVerbatim) {
    std::vector<InputEvent> in{move(0, 0, 0), move(50, 200, 100), move(100, 400, 0)};
    ResampleOptions off;
    off.max_step_px = 0;
    off.min_step_px = 0;
    auto out = resample_trajectory(in, off);
    ASSERT_EQ(out.size(), in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        EXPECT_EQ(out[i].x, in[i].x);
        EXPECT_EQ(out[i].y, in[i].y);
        EXPECT_DOUBLE_EQ(out[i].t, in[i].t);
    }
}

// 补点必须真的发生：200px 的跨度按 6px 一段应该补出几十个点。
TEST(TrajectoryResampleTest, LongSegmentGetsDensified) {
    std::vector<InputEvent> in{move(0, 0, 0), move(100, 200, 0)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    EXPECT_GT(out.size(), 10u);
    // 上限：不超过 max_steps（含端点 1 个）
    EXPECT_LE(out.size(), static_cast<size_t>(o.max_steps) + 2);
}

// 补出来的点必须**落在两个原始采样点之间的走廊里**（样条允许小幅外冲，
// 但不许跑到反方向去 —— 那是插值公式写错的典型症状）。
TEST(TrajectoryResampleTest, InterpolatedPointsStayBetweenEndpoints) {
    std::vector<InputEvent> in{move(0, 0, 0), move(100, 100, 100)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    for (const auto &e : out) {
        EXPECT_GE(e.x, -10);
        EXPECT_LE(e.x, 110);
        EXPECT_GE(e.y, -10);
        EXPECT_LE(e.y, 110);
    }
}

// 过点性：所有原始采样点必须原样出现在输出里（Catmull-Rom 的定义性要求）。
TEST(TrajectoryResampleTest, OriginalPointsAreAllPreserved) {
    std::vector<InputEvent> in{move(0, 0, 0), move(10, 40, 0), move(20, 40, 40), move(30, 0, 40)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    for (const auto &src : in) {
        bool found = false;
        for (const auto &e : out)
            if (e.x == src.x && e.y == src.y)
                found = true;
        EXPECT_TRUE(found) << "missing original point " << src.x << "," << src.y;
    }
}

// 总时长不变：补点只增加密度，不该把操作拉长。
TEST(TrajectoryResampleTest, TotalDurationPreserved) {
    std::vector<InputEvent> in{move(0, 0, 0), move(120, 300, 0), move(300, 300, 200)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    ASSERT_FALSE(out.empty());
    EXPECT_DOUBLE_EQ(out.front().t, in.front().t);
    EXPECT_DOUBLE_EQ(out.back().t, in.back().t);
}

// 时间必须单调不降（回放按 t 推进，乱序会倒放/猛打）。
TEST(TrajectoryResampleTest, TimestampsAreMonotonic) {
    std::vector<InputEvent> in{move(0, 0, 0), move(1, 5, 5), move(2, 10, 10), move(3, 15, 15)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    for (size_t i = 1; i < out.size(); ++i)
        EXPECT_GE(out[i].t, out[i - 1].t);
}

// 短距离段不补点：静止抖动不该膨胀成几十个事件。
TEST(TrajectoryResampleTest, ShortSegmentIsNotDensified) {
    std::vector<InputEvent> in{move(0, 100, 100), move(10, 101, 100)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    EXPECT_EQ(out.size(), 2u) << "1px 的移动不应补点";
}

// **硬约束**：补点绝不能跨过一次点击。点击落点必须逐像素精确，
// 否则"录下来的点这里，放出来点到了别处"。
//
// 判据怎么拧到"确实能抓到 bug"：
//   中间一条 click 把前后的移动切成了两段。若实现把整串当一条笔画补点，
//   (100,0)→(200,0) 这段会被补出 100~200 之间的中间点，而这些点的 t 落在
//   click(11ms) 之后却排在 click 之前 —— 表现为"点击前出现了 x>100 的点"。
//   所以断言必须落在**点击之前的移动点 x 上界**，只看按键事件本身是抓不到的
//   （按键在循环里被原样跳过，无论分不分段都只有一条）。
TEST(TrajectoryResampleTest, ClickBreaksTheStroke) {
    std::vector<InputEvent> in{
        move(0, 0, 0),
        move(10, 100, 0),
        button(11, 100, 0), // 点击在 (100,0)
        move(20, 200, 0),
    };
    ResampleOptions o;
    auto out = resample_trajectory(in, o);

    long btn_index = -1;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i].type == InputEventType::MouseButton) {
            EXPECT_EQ(btn_index, -1) << "按键事件被复制了";
            btn_index = static_cast<long>(i);
            EXPECT_EQ(out[i].x, 100);
        }
    }
    ASSERT_GE(btn_index, 0);

    // 点击之前：只允许出现第一段的点（x ∈ [0,100]）
    for (long i = 0; i < btn_index; ++i)
        if (out[static_cast<size_t>(i)].type == InputEventType::MouseMove)
            EXPECT_LE(out[static_cast<size_t>(i)].x, 100)
                << "点击前的移动点越过了点击位置 —— 补点跨过了点击";

    // 点击之后：只允许出现第二段的点（x ∈ [100,200]）
    for (size_t i = static_cast<size_t>(btn_index) + 1; i < out.size(); ++i)
        if (out[i].type == InputEventType::MouseMove)
            EXPECT_GE(out[i].x, 100)
                << "点击后的移动点退回到点击位置之前 —— 补点跨过了点击";
}

// 两段之间夹一个点击时，补点必须**分段**做：两段各自的点数之和应当等于
// 分开调用两次补点的结果，而不是把 0→200 当成一条线段一口气补完。
// 这条断言直接盯"分段"本身，跨段补偿会立刻把点数打偏。
TEST(TrajectoryResampleTest, ClickSplitsDensificationPerStroke) {
    std::vector<InputEvent> seg1{move(0, 0, 0), move(10, 100, 0)};
    std::vector<InputEvent> seg2{move(20, 100, 0), move(30, 200, 0)};
    ResampleOptions o;
    const size_t a = resample_trajectory(seg1, o).size();
    const size_t b = resample_trajectory(seg2, o).size();

    std::vector<InputEvent> joined = seg1;
    joined.push_back(button(15, 100, 0));
    joined.insert(joined.end(), seg2.begin(), seg2.end());
    const size_t got = resample_trajectory(joined, o).size();

    // 分段补点的总条数 = 两段之和 + 1 条点击
    EXPECT_EQ(got, a + b + 1) << "补点跨过了点击（未按段拆开）";
}

// 只有一条移动事件时不崩、不膨胀。
TEST(TrajectoryResampleTest, SingleMoveIsPassedThrough) {
    std::vector<InputEvent> in{move(0, 10, 20)};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0].x, 10);
}

// 屏幕坐标（sx/sy）存在时也要跟着插值，否则"屏幕坐标回放"会退回跳跃。
TEST(TrajectoryResampleTest, ScreenCoordinatesInterpolated) {
    InputEvent a = move(0, 0, 0);
    a.sx = 1000;
    a.sy = 500;
    InputEvent b = move(100, 200, 0);
    b.sx = 1200;
    b.sy = 500;
    std::vector<InputEvent> in{a, b};
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    ASSERT_GT(out.size(), 2u);
    for (const auto &e : out) {
        EXPECT_GE(e.sx, 1000);
        EXPECT_LE(e.sx, 1200);
    }
    EXPECT_LT(out.front().sx, out.back().sx);
}

// 键盘事件原样不动（不是轨迹的一部分）。
TEST(TrajectoryResampleTest, KeyboardEventsUntouched) {
    std::vector<InputEvent> in{move(0, 0, 0), move(50, 100, 0)};
    InputEvent k;
    k.t = 60;
    k.type = InputEventType::Key;
    k.vk = 'A';
    in.push_back(k);
    ResampleOptions o;
    auto out = resample_trajectory(in, o);
    ASSERT_FALSE(out.empty());
    EXPECT_EQ(out.back().type, InputEventType::Key);
    EXPECT_EQ(out.back().vk, 'A');
}
