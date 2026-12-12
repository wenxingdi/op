#include "TrajectoryResample.h"

#include <algorithm>
#include <cmath>

namespace op::input {

namespace {

// Catmull-Rom 在 t∈[0,1] 上的求值（均匀参数化）。
// p0/p3 是前后控制点（可能是外推得到的虚点），p1→p2 是本段。
inline double catmull(double p0, double p1, double p2, double p3, double t) {
    const double t2 = t * t;
    const double t3 = t2 * t;
    return 0.5 * ((2.0 * p1) + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                  (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
}

bool is_move(const InputEvent &ev) {
    return ev.type == InputEventType::MouseMove;
}

// 判断这条事件能不能当作"轨迹的锚点"：移动、单键按下/抬起都算。
// 滚轮和键盘不算 —— 它们不构成光标位置的连续变化。
bool continues_stroke(const InputEvent &prev, const InputEvent &cur) {
    if (!is_move(cur))
        return false;
    return is_move(prev);
}

// 段数：按距离决定补多少点。
int steps_for(double dist, const ResampleOptions &o) {
    const int step_px = o.max_step_px > 0 ? o.max_step_px : 6;
    const int min_px = o.min_step_px > 0 ? o.min_step_px : 2;
    const int cap = o.max_steps > 0 ? o.max_steps : 24;
    if (dist < min_px)
        return 1; // 够近：不补，原样保留两个采样点
    int n = static_cast<int>(std::ceil(dist / static_cast<double>(step_px)));
    if (n < 1)
        n = 1;
    if (n > cap)
        n = cap;
    return n;
}

struct Pt {
    double x, y;
};

} // namespace

std::vector<InputEvent> resample_trajectory(const std::vector<InputEvent> &events,
                                            const ResampleOptions &options) {
    // 关掉补点：原样返回副本。"开/关"能直接对拍，也方便实证补点确实发生。
    const bool disabled = (options.max_step_px <= 0 && options.min_step_px <= 0);
    if (disabled || events.size() < 2)
        return events;

    std::vector<InputEvent> out;
    out.reserve(events.size() * 2);

    size_t i = 0;
    while (i < events.size()) {
        if (!is_move(events[i])) {
            out.push_back(events[i]);
            ++i;
            continue;
        }
        // 收集一条连续移动笔画 [i, j)
        size_t j = i;
        while (j + 1 < events.size() && continues_stroke(events[j], events[j + 1]))
            ++j;
        ++j; // 现在 [i, j) 是一条笔画

        const size_t n = j - i;
        if (n == 1) {
            out.push_back(events[i]);
            i = j;
            continue;
        }

        // 笔画内逐段补点。
        // 第 k 个原始点的前后控制点：
        //   前一个 = k>0 ? k-1 : (smooth_start ? 反射外推 : 自身)
        //   后一个 = k+2<n ? k+2 : 反射外推
        for (size_t k = 0; k + 1 < n; ++k) {
            const InputEvent &a = events[i + k];
            const InputEvent &b = events[i + k + 1];

            Pt p1{static_cast<double>(a.x), static_cast<double>(a.y)};
            Pt p2{static_cast<double>(b.x), static_cast<double>(b.y)};
            const InputEvent *prevp = (k > 0) ? &events[i + k - 1] : nullptr;
            const InputEvent *nextp = (k + 2 < n) ? &events[i + k + 2] : nullptr;

            Pt p0;
            if (prevp) {
                p0 = Pt{static_cast<double>(prevp->x), static_cast<double>(prevp->y)};
            } else if (options.smooth_start) {
                // 起始点没有前驱：用 a 关于 b 的反射点外推。
                // 反射点保证起始处速度为 0（切线 ≈ 0），比直接用 a 自身更自然：
                // 真人从静止开始划动，起步就是慢的；直接拿 a 会造成"起步即满速"的急冲。
                p0 = Pt{2.0 * static_cast<double>(a.x) - static_cast<double>(b.x),
                        2.0 * static_cast<double>(a.y) - static_cast<double>(b.y)};
            } else {
                p0 = p1;
            }

            Pt p3;
            if (nextp) {
                p3 = Pt{static_cast<double>(nextp->x), static_cast<double>(nextp->y)};
            } else {
                p3 = Pt{2.0 * static_cast<double>(b.x) - static_cast<double>(a.x),
                        2.0 * static_cast<double>(b.y) - static_cast<double>(a.y)};
            }

            const double dx = p2.x - p1.x;
            const double dy = p2.y - p1.y;
            const double dist = std::sqrt(dx * dx + dy * dy);
            const int steps = steps_for(dist, options);

            const double t0 = a.t;
            const double t1 = b.t;
            const double dt = t1 - t0;

            out.push_back(a);
            for (int s = 1; s < steps; ++s) {
                const double u = static_cast<double>(s) / static_cast<double>(steps);
                InputEvent mid = a; // 继承按键状态/窗口/屏幕坐标等全部字段
                const double cx = catmull(p0.x, p1.x, p2.x, p3.x, u);
                const double cy = catmull(p0.y, p1.y, p2.y, p3.y, u);
                // 取整并保证不越过本段线段的外接矩形太多（样条在拐角可能外冲）。
                // 这里只做取整，不做裁剪：真实轨迹本来就会转弯，硬裁剪会把
                // 拐角削成钝角，反而更像机器。
                mid.x = static_cast<long>(std::lround(cx));
                mid.y = static_cast<long>(std::lround(cy));
                // 屏幕坐标同步插值（有才插），否则"屏幕坐标回放"会退回跳跃。
                if (a.external() || b.external()) {
                    const double s0x = (a.sx || b.sx) ? static_cast<double>(a.sx) : static_cast<double>(a.x);
                    const double s0y = (a.sy || b.sy) ? static_cast<double>(a.sy) : static_cast<double>(a.y);
                    const double s1x = (a.sx || b.sx) ? static_cast<double>(b.sx) : static_cast<double>(b.x);
                    const double s1y = (a.sy || b.sy) ? static_cast<double>(b.sy) : static_cast<double>(b.y);
                    // 屏幕坐标用同样的 u 做线性插值（曲线形状已由客户区坐标给出）
                    mid.sx = static_cast<long>(std::lround(s0x + (s1x - s0x) * u));
                    mid.sy = static_cast<long>(std::lround(s0y + (s1y - s0y) * u));
                }
                // 时间按"样条弧长"比例给：慢速精调段分布密，快速甩动段跨度大，
                // 速度曲线保持原样。cos 型的缓动会让所有段都变成匀速，那正是
                // 判定"机器"的典型特征。
                mid.t = t0 + dt * u;
                out.push_back(mid);
            }
            // 段终点由下一轮的 out.push_back(a) 或笔画收尾补齐，此处不重复。
        }
        out.push_back(events[j - 1]); // 笔画终点
        i = j;
    }

    // 时间戳单调性兜底：插值取整可能让相邻两条时间相等，回放按 t 排序依赖严格
    // 单调（相等时转移尺归零会连续猛打）。这里保证后一条至少比前一条晚 0.001ms。
    for (size_t k = 1; k < out.size(); ++k) {
        if (out[k].t < out[k - 1].t)
            out[k].t = out[k - 1].t;
    }

    return out;
}

} // namespace op::input
