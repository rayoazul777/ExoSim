// Fits the N-body ephemeris's J2000 initial conditions to JPL Horizons.
//
//   fit_ephemeris <horizons.csv> <out EphemerisFit.inc> [--train even|early]
//
// Parameters: heliocentric position and velocity of the eight bodies at
// J2000 (48). Residuals: model minus Horizons heliocentric position, divided
// by the distance (i.e. the angle seen from the Sun), at the TRAINING epochs
// only - "even" (default) uses every other epoch, "early" uses 1950-2010 so
// 2012-2050 is pure extrapolation. Starting guess: Standish's J2000 elements.
// Levenberg-Marquardt with finite-difference Jacobian. Deterministic.
#include "Dataset.h"
#include "KeplerOrbit.h"
#include "NBodyEphemeris.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {
constexpr double kAuKm = 1.495978707e8, kJ2000 = 2451545.0, kArcsec = 206264.80624709636;
const char* kNames[Ephem::kBodies] = {"Mercury", "Venus", "Earth", "Mars", "Jupiter", "Saturn", "Uranus", "Neptune"};

struct Obs {
    int body;
    double day;
    glm::dvec3 au;
};

std::vector<Obs> load(const std::string& path) {
    std::vector<Obs> out;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#' || line.rfind("body,", 0) == 0) continue;
        std::stringstream ss(line);
        std::string body, f[4];
        std::getline(ss, body, ',');
        for (auto& x : f) std::getline(ss, x, ',');
        for (int b = 0; b < Ephem::kBodies; ++b)
            if (body == kNames[b])
                out.push_back(
                    {b, std::stod(f[0]) - kJ2000, glm::dvec3(std::stod(f[1]), std::stod(f[2]), std::stod(f[3])) / kAuKm});
    }
    return out;
}

std::vector<double> residuals(const Ephem::Snapshot& x, const std::vector<Obs>& obs, const std::vector<double>& days) {
    auto snaps = Ephem::Propagate(x, days, Ephem::kStepDays, true);
    std::vector<double> r;
    r.reserve(obs.size() * 3);
    for (size_t k = 0; k < obs.size(); ++k) {
        const Obs& o = obs[k];
        glm::dvec3 p = snaps[k][static_cast<size_t>(o.body)].r;
        if (o.body == Ephem::EarthMoon) p = Ephem::EarthFromBarycenter(p, o.day);
        glm::dvec3 d = (p - o.au) / glm::length(o.au);
        r.push_back(d.x);
        r.push_back(d.y);
        r.push_back(d.z);
    }
    return r;
}

double& param(Ephem::Snapshot& x, int k) {
    auto& s = x[static_cast<size_t>(k / 6)];
    int c = k % 6;
    return c < 3 ? s.r[c] : s.v[c - 3];
}

// Solves A x = b (n x n, symmetric positive definite) by Cholesky.
bool cholSolve(std::vector<double> A, std::vector<double> b, int n, std::vector<double>& x) {
    for (int j = 0; j < n; ++j) {
        double s = A[j * n + j];
        for (int k = 0; k < j; ++k) s -= A[j * n + k] * A[j * n + k];
        if (s <= 0.0) return false;
        A[j * n + j] = std::sqrt(s);
        for (int i = j + 1; i < n; ++i) {
            double t = A[i * n + j];
            for (int k = 0; k < j; ++k) t -= A[i * n + k] * A[j * n + k];
            A[i * n + j] = t / A[j * n + j];
        }
    }
    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < i; ++k) b[i] -= A[i * n + k] * b[k];
        b[i] /= A[i * n + i];
    }
    for (int i = n - 1; i >= 0; --i) {
        for (int k = i + 1; k < n; ++k) b[i] -= A[k * n + i] * b[k];
        b[i] /= A[i * n + i];
    }
    x = b;
    return true;
}

double rms(const std::vector<double>& r) {
    double s = 0.0;
    for (double v : r) s += v * v;
    return std::sqrt(s / static_cast<double>(r.size())) * kArcsec;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: fit_ephemeris <horizons.csv> <out.inc> [--train even|early]\n");
        return 2;
    }
    std::string mode = argc >= 5 && std::strcmp(argv[3], "--train") == 0 ? argv[4] : "even";
    std::vector<Obs> all = load(argv[1]), train;
    train.reserve(all.size());
    std::map<double, int> epochIndex;
    for (const Obs& o : all) epochIndex.emplace(o.day, 0);
    int idx = 0;
    for (auto& [d, i] : epochIndex) i = idx++;
    for (const Obs& o : all) {
        bool use = mode == "early" ? o.day <= (2010.0 - 2000.0) * 365.25 + 1.0 : epochIndex[o.day] % 2 == 0;
        if (use) train.push_back(o);
    }
    std::vector<double> days;
    days.reserve(train.size());
    for (const Obs& o : train) days.push_back(o.day);
    std::printf("%zu observations, %zu used for training (%s)\n", all.size(), train.size(), mode.c_str());

    // Starting guess: Standish J2000 (two-body) states.
    Ephem::Snapshot x{};
    for (const auto& p : Dataset::DemoSolarSystem()) {
        for (int b = 0; b < Ephem::kBodies; ++b)
            if (p.name == kNames[b]) {
                KeplerOrbit k(p.elements);
                x[static_cast<size_t>(b)].r = k.positionAtTime(0.0);
                x[static_cast<size_t>(b)].v = k.velocityAtTime(0.0);
            }
    }
    const int n = Ephem::kBodies * 6;
    std::vector<double> r = residuals(x, train, days);
    double lambda = 1e-3, prevRms = 1e30;
    std::printf("start: rms %.2f arcsec\n", rms(r));
    for (int iter = 0; iter < 25; ++iter) {
        const size_t m = r.size();
        std::vector<double> J(m * n);
        // Jacobian columns are independent propagations: run them in parallel.
        std::vector<std::future<void>> cols;
        cols.reserve(static_cast<size_t>(n));
        for (int k = 0; k < n; ++k)
            cols.push_back(std::async(std::launch::async, [&, k] {
                Ephem::Snapshot y = x;
                double& pk = param(y, k);
                double h = (k % 6 < 3 ? 1e-7 : 1e-9) * std::max(1.0, std::fabs(pk) * (k % 6 < 3 ? 1.0 : 100.0));
                pk += h;
                std::vector<double> ry = residuals(y, train, days);
                for (size_t i = 0; i < m; ++i) J[i * n + k] = (ry[i] - r[i]) / h;
            }));
        for (auto& c : cols) c.get();
        std::vector<double> JtJ(n * n, 0.0), Jtr(n, 0.0);
        for (size_t i = 0; i < m; ++i)
            for (int a = 0; a < n; ++a) {
                double ja = J[i * n + a];
                if (ja == 0.0) continue;
                Jtr[a] -= ja * r[i];
                for (int b = 0; b <= a; ++b) JtJ[a * n + b] += ja * J[i * n + b];
            }
        for (int a = 0; a < n; ++a)
            for (int b = 0; b < a; ++b) JtJ[b * n + a] = JtJ[a * n + b];
        bool accepted = false;
        for (int tries = 0; tries < 12 && !accepted; ++tries) {
            std::vector<double> A = JtJ, dx;
            for (int a = 0; a < n; ++a) A[a * n + a] *= 1.0 + lambda;
            if (!cholSolve(A, Jtr, n, dx)) {
                lambda *= 10.0;
                continue;
            }
            Ephem::Snapshot y = x;
            for (int k = 0; k < n; ++k) param(y, k) += dx[static_cast<size_t>(k)];
            std::vector<double> ry = residuals(y, train, days);
            if (rms(ry) < rms(r)) {
                x = y;
                r = ry;
                lambda = std::max(lambda * 0.3, 1e-9);
                accepted = true;
            } else {
                lambda *= 10.0;
            }
        }
        std::printf("iter %2d: rms %.4f arcsec  lambda %.1e\n", iter, rms(r), lambda);
        std::fflush(stdout);
        if (!accepted || (iter > 3 && prevRms - rms(r) < 1e-4 * prevRms)) break;
        prevRms = rms(r);
    }

    // Per-planet worst angle over ALL epochs (training and held out).
    std::vector<double> allDays;
    allDays.reserve(all.size());
    for (const Obs& o : all) allDays.push_back(o.day);
    auto snaps = Ephem::Propagate(x, allDays, Ephem::kStepDays, true);
    double worstTrain[Ephem::kBodies] = {}, worstHeld[Ephem::kBodies] = {};
    for (size_t k = 0; k < all.size(); ++k) {
        const Obs& o = all[k];
        glm::dvec3 p = snaps[k][static_cast<size_t>(o.body)].r;
        if (o.body == Ephem::EarthMoon) p = Ephem::EarthFromBarycenter(p, o.day);
        double ang = glm::length(p - o.au) / glm::length(o.au) * kArcsec;
        bool isTrain = mode == "early" ? o.day <= 3653.5 : epochIndex[o.day] % 2 == 0;
        double& w = isTrain ? worstTrain[o.body] : worstHeld[o.body];
        w = std::max(w, ang);
    }
    for (int b = 0; b < Ephem::kBodies; ++b)
        std::printf("%-8s worst training %7.3f\"   worst held-out %7.3f\"\n", kNames[b], worstTrain[b], worstHeld[b]);

    std::FILE* f = std::fopen(argv[2], "w");
    if (!f) return 1;
    std::fprintf(f, "// Generated by tools/fit_ephemeris from %s (training: %s). Do not edit.\n",
                 "horizons_planets_1950_2050.csv", mode.c_str());
    std::fprintf(f, "// Heliocentric J2000 ecliptic states (AU, AU/day) at J2000.0 TDB, in Ephem::Body order.\n");
    for (int b = 0; b < Ephem::kBodies; ++b) {
        const auto& s = x[static_cast<size_t>(b)];
        std::fprintf(f, "x[%d].r = glm::dvec3(%.17g, %.17g, %.17g); // %s\n", b, s.r.x, s.r.y, s.r.z, kNames[b]);
        std::fprintf(f, "x[%d].v = glm::dvec3(%.17g, %.17g, %.17g);\n", b, s.v.x, s.v.y, s.v.z);
    }
    std::fclose(f);
    return 0;
}
