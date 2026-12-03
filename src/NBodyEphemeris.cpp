#include "NBodyEphemeris.h"
#include "Log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <cmath>
#include <numeric>

namespace Ephem {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kAuKm = 1.495978707e8;
constexpr double kDaySec = 86400.0;
constexpr double kCAuPerDay = 299792.458 * kDaySec / kAuKm; // 173.14 AU/day

double toAuDay(double gmKm3s2) { return gmKm3s2 * kDaySec * kDaySec / (kAuKm * kAuKm * kAuKm); }

// DE440 GM values, km^3/s^2 (Park et al. 2021). Planet systems include moons.
const double kSunGM = toAuDay(132712440041.279419);
const double kPlanetGM[kBodies] = {
    toAuDay(22031.868551), // Mercury
    toAuDay(324858.592000), // Venus
    toAuDay(398600.435507 + 4902.800118), // Earth + Moon
    toAuDay(42828.375816), // Mars system
    toAuDay(126712764.100000), // Jupiter system
    toAuDay(37940584.841800), // Saturn system
    toAuDay(5794556.400000), // Uranus system
    toAuDay(6836527.100580), // Neptune system
};
constexpr double kMoonMassFraction = 4902.800118 / (398600.435507 + 4902.800118); // Moon / (Earth+Moon)

// Barycentric state of Sun (index 0) and planets (1..8), as plain doubles:
// the integrator's inner loop stays fast even in unoptimized (Debug) builds,
// where glm's vector operators would be out-of-line calls.
constexpr int kN = kBodies + 1;
struct Sys {
    double r[kN][3], v[kN][3];
};

double gmOf(int i) { return i == 0 ? kSunGM : kPlanetGM[i - 1]; }

void accel(const double (*r)[3], const double (*v)[3], double (*a)[3], bool gr) {
    for (int i = 0; i < kN; ++i) a[i][0] = a[i][1] = a[i][2] = 0.0;
    for (int i = 0; i < kN; ++i) {
        const double gi = gmOf(i);
        for (int j = i + 1; j < kN; ++j) {
            const double dx = r[j][0] - r[i][0], dy = r[j][1] - r[i][1], dz = r[j][2] - r[i][2];
            const double r2 = dx * dx + dy * dy + dz * dz, inv3 = 1.0 / (r2 * std::sqrt(r2));
            const double fi = gmOf(j) * inv3, fj = gi * inv3;
            a[i][0] += fi * dx;
            a[i][1] += fi * dy;
            a[i][2] += fi * dz;
            a[j][0] -= fj * dx;
            a[j][1] -= fj * dy;
            a[j][2] -= fj * dz;
        }
    }
    if (!gr) return;
    // 1PN correction from the Sun (Schwarzschild, harmonic gauge, test-particle form):
    // a = GM/(c^2 r^3) [ (4 GM/r - v^2) r + 4 (r.v) v ], r and v relative to the Sun.
    const double c2 = kCAuPerDay * kCAuPerDay;
    for (int i = 1; i < kN; ++i) {
        const double x = r[i][0] - r[0][0], y = r[i][1] - r[0][1], z = r[i][2] - r[0][2];
        const double vx = v[i][0] - v[0][0], vy = v[i][1] - v[0][1], vz = v[i][2] - v[0][2];
        const double rr = std::sqrt(x * x + y * y + z * z), v2 = vx * vx + vy * vy + vz * vz;
        const double rv = x * vx + y * vy + z * vz, k = kSunGM / (c2 * rr * rr * rr);
        const double cr = 4.0 * kSunGM / rr - v2, cv = 4.0 * rv;
        a[i][0] += k * (cr * x + cv * vx);
        a[i][1] += k * (cr * y + cv * vy);
        a[i][2] += k * (cr * z + cv * vz);
    }
}

void rk4(Sys& s, double h, bool gr) {
    double k1v[kN][3], k2r[kN][3], k2v[kN][3], k3r[kN][3], k3v[kN][3], k4r[kN][3], k4v[kN][3];
    double tr[kN][3], tv[kN][3];
    accel(s.r, s.v, k1v, gr);
    for (int i = 0; i < kN; ++i)
        for (int c = 0; c < 3; ++c) {
            tr[i][c] = s.r[i][c] + 0.5 * h * s.v[i][c];
            tv[i][c] = s.v[i][c] + 0.5 * h * k1v[i][c];
            k2r[i][c] = tv[i][c];
        }
    accel(tr, tv, k2v, gr);
    for (int i = 0; i < kN; ++i)
        for (int c = 0; c < 3; ++c) {
            tr[i][c] = s.r[i][c] + 0.5 * h * k2r[i][c];
            tv[i][c] = s.v[i][c] + 0.5 * h * k2v[i][c];
            k3r[i][c] = tv[i][c];
        }
    accel(tr, tv, k3v, gr);
    for (int i = 0; i < kN; ++i)
        for (int c = 0; c < 3; ++c) {
            tr[i][c] = s.r[i][c] + h * k3r[i][c];
            tv[i][c] = s.v[i][c] + h * k3v[i][c];
            k4r[i][c] = tv[i][c];
        }
    accel(tr, tv, k4v, gr);
    for (int i = 0; i < kN; ++i)
        for (int c = 0; c < 3; ++c) {
            s.r[i][c] += h / 6.0 * (s.v[i][c] + 2.0 * k2r[i][c] + 2.0 * k3r[i][c] + k4r[i][c]);
            s.v[i][c] += h / 6.0 * (k1v[i][c] + 2.0 * k2v[i][c] + 2.0 * k3v[i][c] + k4v[i][c]);
        }
}

glm::dvec3 get(const double (*a)[3], int i) { return {a[i][0], a[i][1], a[i][2]}; }
void put(double (*a)[3], int i, const glm::dvec3& x) {
    a[i][0] = x.x;
    a[i][1] = x.y;
    a[i][2] = x.z;
}

Sys toBarycentric(const Snapshot& helio) {
    Sys s{};
    double mtot = kSunGM;
    glm::dvec3 R(0.0), V(0.0);
    for (int i = 0; i < kBodies; ++i) {
        mtot += kPlanetGM[i];
        R += kPlanetGM[i] * helio[static_cast<size_t>(i)].r;
        V += kPlanetGM[i] * helio[static_cast<size_t>(i)].v;
    }
    // Sun at -sum(m r)/M relative to the barycenter.
    const glm::dvec3 sunR = -R / mtot, sunV = -V / mtot;
    put(s.r, 0, sunR);
    put(s.v, 0, sunV);
    for (int i = 0; i < kBodies; ++i) {
        put(s.r, i + 1, sunR + helio[static_cast<size_t>(i)].r);
        put(s.v, i + 1, sunV + helio[static_cast<size_t>(i)].v);
    }
    return s;
}

Snapshot toHelio(const Sys& s) {
    Snapshot h;
    for (int i = 0; i < kBodies; ++i) {
        h[static_cast<size_t>(i)].r = get(s.r, i + 1) - get(s.r, 0);
        h[static_cast<size_t>(i)].v = get(s.v, i + 1) - get(s.v, 0);
    }
    return h;
}

// Integrate from t=0 to `to` in steps of at most h.
void integrateTo(Sys& s, double& t, double to, double h, bool gr) {
    while (std::fabs(to - t) > 1e-12) {
        double step = std::clamp(to - t, -h, h);
        rk4(s, step, gr);
        t += step;
    }
}
} // namespace

double SunGM() { return kSunGM; }
double PlanetGM(int body) { return kPlanetGM[body]; }

const Snapshot& FittedInitialState() {
    static const Snapshot s = [] {
        Snapshot x{};
        // clang-format off
#include "EphemerisFit.inc"
        // clang-format on
        return x;
    }();
    return s;
}

std::vector<Snapshot> Propagate(const Snapshot& initial, const std::vector<double>& days, double stepDays, bool relativity) {
    std::vector<Snapshot> out(days.size());
    std::vector<size_t> order(days.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return days[a] < days[b]; });
    // Forward from 0 over the non-negative times, backward over the negative ones.
    const Sys start = toBarycentric(initial);
    Sys s = start;
    double t = 0.0;
    for (size_t k : order)
        if (days[k] >= 0.0) {
            integrateTo(s, t, days[k], stepDays, relativity);
            out[k] = toHelio(s);
        }
    s = start;
    t = 0.0;
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        if (days[*it] < 0.0) {
            integrateTo(s, t, days[*it], stepDays, relativity);
            out[*it] = toHelio(s);
        }
    return out;
}

glm::dvec3 MoonGeocentric(double days) {
    const double T = days / 36525.0, d2r = kPi / 180.0;
    const double Lp = 218.3164477 + 481267.88123421 * T, D = 297.8501921 + 445267.1114034 * T;
    const double M = 357.5291092 + 35999.0502909 * T, Mp = 134.9633964 + 477198.8675055 * T;
    const double F = 93.2720950 + 483202.0175233 * T;
    double lon = Lp + 6.289 * std::sin(Mp * d2r) + 1.274 * std::sin((2 * D - Mp) * d2r) + 0.658 * std::sin(2 * D * d2r) +
                 0.214 * std::sin(2 * Mp * d2r) - 0.186 * std::sin(M * d2r) - 0.114 * std::sin(2 * F * d2r);
    double lat = 5.128 * std::sin(F * d2r) + 0.281 * std::sin((Mp + F) * d2r) + 0.278 * std::sin((Mp - F) * d2r);
    double distKm =
        385000.56 - 20905.355 * std::cos(Mp * d2r) - 3699.111 * std::cos((2 * D - Mp) * d2r) - 2955.968 * std::cos(2 * D * d2r);
    lon -= 1.3970 * T; // general precession: ecliptic of date -> J2000 longitude (latitude change negligible here)
    const double l = lon * d2r, b = lat * d2r, r = distKm / kAuKm;
    return {r * std::cos(b) * std::cos(l), r * std::cos(b) * std::sin(l), r * std::sin(b)};
}

glm::dvec3 EarthFromBarycenter(const glm::dvec3& emb, double days) { return emb - kMoonMassFraction * MoonGeocentric(days); }

void Table::build(const Snapshot& initial, double startDays, double endDays, double sampleDays) {
    m_step = sampleDays;
    const int n = static_cast<int>(std::ceil((endDays - startDays) / sampleDays)) + 1;
    m_start = startDays;
    m_end = startDays + (n - 1) * sampleDays;
    std::vector<double> times(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) times[static_cast<size_t>(i)] = startDays + i * sampleDays;
    m_samples = Propagate(initial, times, kStepDays, true);
    // Heliocentric Newtonian accelerations for the quintic interpolant
    // (the 1PN term is ~1e-8 of this and irrelevant to interpolation).
    for (Snapshot& snap : m_samples)
        for (int i = 0; i < kBodies; ++i) {
            const glm::dvec3 ri = snap[static_cast<size_t>(i)].r;
            glm::dvec3 a = -(kSunGM + kPlanetGM[i]) * ri / std::pow(glm::length(ri), 3.0);
            for (int j = 0; j < kBodies; ++j) {
                if (j == i) continue;
                const glm::dvec3 rj = snap[static_cast<size_t>(j)].r, d = rj - ri;
                a += kPlanetGM[j] * (d / std::pow(glm::length(d), 3.0) - rj / std::pow(glm::length(rj), 3.0));
            }
            snap[static_cast<size_t>(i)].a = a;
        }
}

namespace {
// Quintic Hermite on [0,1] through position, velocity and acceleration at both ends.
glm::dvec3 hermite(const State& a, const State& b, double h, double u, glm::dvec3* vel) {
    const double u2 = u * u, u3 = u2 * u, u4 = u3 * u, u5 = u4 * u;
    const double H0 = 1 - 10 * u3 + 15 * u4 - 6 * u5, H1 = u - 6 * u3 + 8 * u4 - 3 * u5;
    const double H2 = 0.5 * u2 - 1.5 * u3 + 1.5 * u4 - 0.5 * u5, H3 = 0.5 * u3 - u4 + 0.5 * u5;
    const double H4 = -4 * u3 + 7 * u4 - 3 * u5, H5 = 10 * u3 - 15 * u4 + 6 * u5;
    if (vel) {
        const double D0 = -30 * u2 + 60 * u3 - 30 * u4, D1 = 1 - 18 * u2 + 32 * u3 - 15 * u4;
        const double D2 = u - 4.5 * u2 + 6 * u3 - 2.5 * u4, D3 = 1.5 * u2 - 4 * u3 + 2.5 * u4;
        const double D4 = -12 * u2 + 28 * u3 - 15 * u4, D5 = 30 * u2 - 60 * u3 + 30 * u4;
        *vel = (D0 * a.r + D5 * b.r) / h + D1 * a.v + D4 * b.v + h * (D2 * a.a + D3 * b.a);
    }
    return H0 * a.r + H5 * b.r + h * (H1 * a.v + H4 * b.v) + h * h * (H2 * a.a + H3 * b.a);
}
} // namespace

glm::dvec3 Table::position(int body, double days, bool earth) const {
    double x = (days - m_start) / m_step;
    size_t i = static_cast<size_t>(std::clamp(std::floor(x), 0.0, static_cast<double>(m_samples.size() - 2)));
    const auto b = static_cast<size_t>(body);
    glm::dvec3 p = hermite(m_samples[i][b], m_samples[i + 1][b], m_step, x - static_cast<double>(i), nullptr);
    return earth && body == EarthMoon ? EarthFromBarycenter(p, days) : p;
}

glm::dvec3 Table::velocity(int body, double days) const {
    double x = (days - m_start) / m_step;
    size_t i = static_cast<size_t>(std::clamp(std::floor(x), 0.0, static_cast<double>(m_samples.size() - 2)));
    const auto b = static_cast<size_t>(body);
    glm::dvec3 v;
    hermite(m_samples[i][b], m_samples[i + 1][b], m_step, x - static_cast<double>(i), &v);
    return v;
}

namespace {
struct SharedState {
    std::once_flag started;
    std::future<void> done;
    std::atomic<bool> ready{false};
    Table table;
};
SharedState& shared() {
    static SharedState s;
    return s;
}
} // namespace

void StartBuilding() {
    SharedState& s = shared();
    std::call_once(s.started, [&s] {
        s.done = std::async(std::launch::async, [&s] {
            const auto t0 = std::chrono::steady_clock::now();
            s.table.build(FittedInitialState(), kSharedStartDays, kSharedEndDays);
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            Log::Info("ephemeris",
                      Log::Cat("N-body planetary ephemeris ready, 1900-2100 (", static_cast<int>(secs * 1000.0), " ms)."),
                      {{"ms", secs * 1000.0}});
            s.ready.store(true, std::memory_order_release);
        });
    });
}

const Table* SharedIfReady() {
    SharedState& s = shared();
    return s.ready.load(std::memory_order_acquire) ? &s.table : nullptr;
}

const Table& Shared() {
    StartBuilding();
    shared().done.wait();
    return shared().table;
}

} // namespace Ephem
