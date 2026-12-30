// Pans (pr/app_pan.h).

#include "pr/app_pan.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/memory.h"

namespace pr_impl {

namespace {

// The most fingers that a pan follows. The touches after them are the content's.
constexpr uint32_t kPanTouches = 10;

// The moves that the speed is measured over: the milliseconds before the lift, and the most moves in them. A finger
// that rests for longer than the last before it lifts has no speed.
constexpr double kPanSpeedSpan = 100;
constexpr uint32_t kPanSamples = 20;
constexpr double kPanRest = 40;

// A pan along two axes that sets out this many times farther along one than along the other keeps to it.
constexpr float kPanRail = 2;

// The px that a finger on one axis moves across it to turn, before it has moved as far along it.
constexpr float kPanTurn = 16;

// The share of its speed that an exponential coast keeps each millisecond (UIScrollView.DecelerationRate.normal), and
// the speed in px per ms at which it rests.
constexpr double kExponentialKeep = 0.998;
constexpr double kExponentialRest = 0.01;

// A spline coast's constants, which are those of Android's OverScroller for a display of 160 dots per inch, whose
// pixels the logical pixels are: the friction, the deceleration in px per s² that it scales, the tension's inflexion,
// and the exponent of the deceleration.
constexpr double kSplineFriction = 0.015;
constexpr double kSplineDeceleration = 9.80665 * 39.37 * 160 * 0.84;
constexpr double kSplineInflexion = 0.35;
constexpr double kSplineRate = 2.3582017;   // ln 0.78 / ln 0.9

struct PanTouch {
    uint32_t id;
    PrVec2 at;
};

// The mean movement of the fingers up to a time.
struct PanSample {
    PrClockTime time;
    PrVec2 moved;
};

// What the touches do.
enum {
    PanState_None,      // no finger is down, or nothing coasts
    PanState_Pending,   // the fingers have not moved past the slop
    PanState_Panning,
    PanState_Rejected,  // the fingers that are down are the content's
};
typedef uint8_t PanState;

struct Pan {
    PrAppPanOptions options;
    PanState state;
    PrAppPanFlags flags;        // the ways that the touches may set out
    PrAppPanFlags rail;         // the axes that a pan moves along: one, if it set out along it, until it turns
    PrVec2 turned;              // the movement that a pan on one axis last went along it, or has made across it since
    bool caught;                // the first touch stopped a coast, so the content never had the touches
    PanTouch touches[kPanTouches];
    uint32_t count;
    PrVec2 origin;              // where the first finger went down
    PrVec2 moved;               // the mean movement of the fingers since then
    PanSample samples[kPanSamples];
    uint32_t sampled;           // the samples noted, which names the next slot of the ring

    // A coast: when it began, its velocity then in px per ms, and how far it has scrolled.
    bool coasts;
    PrClockTime started;
    PrVec2 velocity;
    PrVec2 coasted;
};

PanTouch* PR_NULLABLE touchOf(Pan* pan, uint32_t id) {
    for (uint32_t i = 0; i < pan->count; ++i) {
        if (pan->touches[i].id == id)
            return &pan->touches[i];
    }
    return nullptr;
}

// Returns the part of `v` along the axes of `flags`.
PrVec2 along(PrVec2 v, PrAppPanFlags flags) {
    return PrVec2{(flags & PrAppPanFlag_X) != 0 ? v.x : 0, (flags & PrAppPanFlag_Y) != 0 ? v.y : 0};
}

void sample(Pan* pan, PrClockTime time) {
    pan->samples[pan->sampled++ % kPanSamples] = PanSample{time, pan->moved};
}

// Returns the velocity of the fingers at `time`, in px per ms: the slope of the line that fits their last moves best.
PrVec2 velocityAt(const Pan* pan, PrClockTime time) {
    uint32_t count = pan->sampled < kPanSamples ? pan->sampled : kPanSamples;
    if (count < 2 || time - pan->samples[(pan->sampled - 1) % kPanSamples].time > kPanRest)
        return PrVec2{};
    double n = 0;
    double t = 0;
    double x = 0;
    double y = 0;
    double tt = 0;
    double tx = 0;
    double ty = 0;
    for (uint32_t i = 1; i <= count; ++i) {
        const PanSample& s = pan->samples[(pan->sampled - i) % kPanSamples];
        double at = s.time - time;
        if (-at > kPanSpeedSpan)
            break;
        n += 1;
        t += at;
        x += double(s.moved.x);
        y += double(s.moved.y);
        tt += at * at;
        tx += at * double(s.moved.x);
        ty += at * double(s.moved.y);
    }
    double spread = n * tt - t * t;
    if (n < 2 || spread <= 0)
        return PrVec2{};
    return PrVec2{float((n * tx - t * x) / spread), float((n * ty - t * y) / spread)};
}

// Writes the Scroll of `phase` at `time` that moves the content by `delta`, which is against the fingers' movement.
void writeScroll(const Pan* pan, PrAppScrollPhase phase, PrVec2 delta, PrClockTime time, PrAppModifierFlags modifiers,
        PrAppEvent* out) {
    *out = PrAppEvent{};
    out->kind = PrAppEventKind_Scroll;
    out->modifiers = modifiers;
    out->time = time;
    out->scroll.position = pan->origin;
    out->scroll.delta = delta;
    out->scroll.unit = PrAppScrollUnit_Pixel;
    out->scroll.phase = phase;
}

// Decides a pending drag that has moved past the slop, and returns true if it pans.
bool decide(Pan* pan) {
    bool x = prF32Abs(pan->moved.x) > prF32Abs(pan->moved.y);
    PrAppPanFlags way = 0;
    if (x)
        way = pan->moved.x > 0 ? PrAppPanFlag_Left : PrAppPanFlag_Right;
    else
        way = pan->moved.y > 0 ? PrAppPanFlag_Up : PrAppPanFlag_Down;
    if ((pan->flags & way) == 0) {
        pan->state = PanState_Rejected;
        return false;
    }
    float far = prF32Abs(x ? pan->moved.x : pan->moved.y);
    float near = prF32Abs(x ? pan->moved.y : pan->moved.x);
    pan->rail = pan->flags;
    if (far >= near * kPanRail)
        pan->rail &= x ? PrAppPanFlag_X : PrAppPanFlag_Y;
    pan->state = PanState_Panning;
    return true;
}

// Lets a pan that moves along one axis leave it, once the fingers' last `step` has them move across it by more than
// they drift as they follow it.
void turn(Pan* pan, PrVec2 step) {
    bool x = (pan->rail & PrAppPanFlag_Y) == 0;
    pan->turned = PrVec2{pan->turned.x + step.x, pan->turned.y + step.y};
    float followed = prF32Abs(x ? pan->turned.x : pan->turned.y);
    float across = prF32Abs(x ? pan->turned.y : pan->turned.x);
    if (across > kPanTurn)
        pan->rail = pan->flags;
    else if (followed > kPanTurn)
        pan->turned = PrVec2{};
}

// Moves the finger of `event`, and returns whose the event is.
PrAppPanResult move(Pan* pan, PanTouch& touch, const PrAppEvent* event, PrAppEvent* scroll) {
    PrVec2 at = event->pointer.position;
    PrVec2 step{(at.x - touch.at.x) / float(pan->count), (at.y - touch.at.y) / float(pan->count)};
    touch.at = at;
    pan->moved = PrVec2{pan->moved.x + step.x, pan->moved.y + step.y};
    sample(pan, event->time);
    if (pan->state == PanState_Panning) {
        turn(pan, step);
        PrVec2 delta = along(PrVec2{-step.x, -step.y}, pan->rail);
        writeScroll(pan, PrAppScrollPhase_Change, delta, event->time, event->modifiers, scroll);
        return PrAppPanResult_Scroll;
    }
    // A finger that caught a coast goes on scrolling without a slop, since the content has no other use for it.
    float distance = prF32Hypot(pan->moved.x, pan->moved.y);
    float slop = pan->caught ? 0 : pan->options.slop;
    if (distance <= slop)
        return pan->caught ? PrAppPanResult_Taken : PrAppPanResult_Content;
    if (!decide(pan))
        return pan->caught ? PrAppPanResult_Taken : PrAppPanResult_Content;
    // The content starts to move from where the slop ends, so that it does not jump.
    float beyond = (distance - slop) / distance;
    PrVec2 delta = along(PrVec2{-pan->moved.x * beyond, -pan->moved.y * beyond}, pan->rail);
    writeScroll(pan, PrAppScrollPhase_Begin, delta, event->time, event->modifiers, scroll);
    return PrAppPanResult_Begin;
}

PrAppPanResult press(Pan* pan, const PrAppEvent* event, PrAppPanFlags flags) {
    if (pan->count == 0) {
        *pan = Pan{
            .options = pan->options,
            .state = PanState_Pending,
            .flags = flags,
            .caught = pan->coasts,
            .origin = event->pointer.position,
        };
    } else if (pan->state == PanState_Pending) {
        pan->flags &= flags;
    }
    if (pan->count == kPanTouches || touchOf(pan, event->pointer.id) != nullptr)
        return PrAppPanResult_Content;
    pan->touches[pan->count++] = PanTouch{event->pointer.id, event->pointer.position};
    sample(pan, event->time);
    return pan->state == PanState_Panning || pan->caught ? PrAppPanResult_Taken : PrAppPanResult_Content;
}

// Lifts the finger of `event`, or takes it away if the system canceled it, which leaves no coast.
PrAppPanResult lift(Pan* pan, PanTouch& touch, const PrAppEvent* event, PrAppEvent* scroll) {
    bool panning = pan->state == PanState_Panning;
    bool taken = panning || pan->caught;
    touch = pan->touches[pan->count - 1];
    --pan->count;
    if (pan->count != 0)
        return taken ? PrAppPanResult_Taken : PrAppPanResult_Content;
    pan->state = PanState_None;
    pan->caught = false;
    if (!panning)
        return taken ? PrAppPanResult_Taken : PrAppPanResult_Content;
    writeScroll(pan, PrAppScrollPhase_End, PrVec2{}, event->time, event->modifiers, scroll);
    PrVec2 velocity = along(velocityAt(pan, event->time), pan->rail);
    float speed = prF32Hypot(velocity.x, velocity.y) * 1000;
    if (event->kind == PrAppEventKind_PointerCancel || speed < pan->options.minSpeed)
        return PrAppPanResult_Scroll;
    float scale = speed > pan->options.maxSpeed ? pan->options.maxSpeed / speed : 1;
    pan->coasts = true;
    pan->started = event->time;
    pan->velocity = PrVec2{-velocity.x * scale, -velocity.y * scale};
    pan->coasted = PrVec2{};
    return PrAppPanResult_Scroll;
}

// Returns how far a coast that begins at `speed`, in px per ms, has gone after `elapsed` ms, and whether it rests.
double coastDistance(PrAppPanCoast coast, double speed, double elapsed, bool* rests) {
    if (coast == PrAppPanCoast_Exponential) {
        double rate = prF64Log(kExponentialKeep);
        double duration = speed > kExponentialRest ? prF64Log(kExponentialRest / speed) / rate : 0;
        *rests = elapsed >= duration;
        double at = *rests ? duration : elapsed;
        return speed * (prF64Exp(rate * at) - 1) / rate;
    }
    double scale = kSplineFriction * kSplineDeceleration;
    double l = prF64Log(kSplineInflexion * speed * 1000 / scale);
    double duration = 1000 * prF64Exp(l / (kSplineRate - 1));
    double distance = scale * prF64Exp(kSplineRate / (kSplineRate - 1) * l);
    *rests = elapsed >= duration;
    if (*rests)
        return distance;
    return distance * (1 - prF64Pow(1 - elapsed / duration, kSplineRate));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrAppPan : Pan {};

PrAppPanOptions prAppPanOptionsDefault(void) {
#if defined(__APPLE__)
    return PrAppPanOptions{.slop = 10, .minSpeed = 50, .maxSpeed = 8000, .coast = PrAppPanCoast_Exponential};
#else
    return PrAppPanOptions{.slop = 8, .minSpeed = 50, .maxSpeed = 8000, .coast = PrAppPanCoast_Spline};
#endif
}

PrAppPan* prAppPanCreate(const PrAppPanOptions* options) {
    PrAppPan* pan = allocZeroed<PrAppPan>();
    pan->options = *options;
    return pan;
}

void prAppPanDestroy(PrAppPan* PR_NULLABLE pan) {
    prMemoryFree(pan);
}

PrAppPanResult prAppPanEvent(PrAppPan* pan, const PrAppEvent* event, PrAppPanFlags flags, PrAppEvent* scroll) {
    bool pointer = event->kind == PrAppEventKind_PointerDown || event->kind == PrAppEventKind_PointerMove ||
        event->kind == PrAppEventKind_PointerUp || event->kind == PrAppEventKind_PointerCancel;
    if (!pointer || event->pointer.type != PrAppPointerType_Touch)
        return PrAppPanResult_Content;
    if (event->kind == PrAppEventKind_PointerDown)
        return press(pan, event, flags);
    PanTouch* touch = touchOf(pan, event->pointer.id);
    if (touch == nullptr)
        return PrAppPanResult_Content;
    if (event->kind != PrAppEventKind_PointerMove)
        return lift(pan, *touch, event, scroll);
    if (pan->state == PanState_Rejected)
        return pan->caught ? PrAppPanResult_Taken : PrAppPanResult_Content;
    return move(pan, *touch, event, scroll);
}

void prAppPanReject(PrAppPan* pan) {
    pan->coasts = false;
    if (pan->count != 0)
        pan->state = PanState_Rejected;
}

bool prAppPanCoasts(const PrAppPan* pan) {
    return pan->coasts;
}

bool prAppPanCoast(PrAppPan* pan, PrClockTime time, PrAppEvent* scroll) {
    if (!pan->coasts)
        return false;
    double speed = double(prF32Hypot(pan->velocity.x, pan->velocity.y));
    double elapsed = time > pan->started ? time - pan->started : 0;
    bool rests = false;
    float share = float(coastDistance(pan->options.coast, speed, elapsed, &rests) / speed);
    PrVec2 coasted{pan->velocity.x * share, pan->velocity.y * share};
    PrVec2 delta{coasted.x - pan->coasted.x, coasted.y - pan->coasted.y};
    pan->coasted = coasted;
    pan->coasts = !rests;
    writeScroll(pan, rests ? PrAppScrollPhase_End : PrAppScrollPhase_Momentum, delta, time, 0, scroll);
    return true;
}

void prAppPanStop(PrAppPan* pan) {
    pan->coasts = false;
}
