// NB group: the N-body ephemeris (src/NBodyEphemeris.*) - integrator
// accuracy, relativity, interpolation, and held-out agreement with JPL
// Horizons (DE441). The fit (tools/fit_ephemeris) used the even-numbered
// epochs of tests/data/horizons_planets_1950_2050.csv; the odd-numbered
// epochs are checked here and were never seen by the fit.
#include "Harness.h"
#include "Lambert.h"
#include "NBodyEphemeris.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

#ifndef EXOSIM_TEST_DATA_DIR
#define EXOSIM_TEST_DATA_DIR "tests/data"
#endif

namespace {
constexpr double kAuKm = 1.495978707e8, kJ2000 = 2451545.0, kArcsec = 206264.80624709636;
const char* kNames[Ephem::kBodies] = {"Mercury", "Venus", "Earth", "Mars", "Jupiter", "Saturn", "Uranus", "Neptune"};

struct Obs {
    int body;
    double day;
    glm::dvec3 au;
    int epoch;
};

std::vector<Obs> loadObs() {
    std::vector<Obs> out;
    std::ifstream in(std::string(EXOSIM_TEST_DATA_DIR) + "/horizons_planets_1950_2050.csv");
    std::string line;
    std::map<double, int> epochs;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#' || line.rfind("body,", 0) == 0) continue;
        std::stringstream ss(line);
        std::string body, f[4];
        std::getline(ss, body, ',');
        for (auto& x : f) std::getline(ss, x, ',');
        for (int b = 0; b < Ephem::kBodies; ++b)
            if (body == kNames[b]) {
                double day = std::stod(f[0]) - kJ2000;
                epochs.emplace(day, 0);
                out.push_back({b, day, glm::dvec3(std::stod(f[1]), std::stod(f[2]), std::stod(f[3])) / kAuKm, 0});
            }
    }
    int i = 0;
    for (auto& [d, e] : epochs) e = i++;
    for (Obs& o : out) o.epoch = epochs[o.day];
    return out;
}

double energy(const Ephem::Snapshot& h) {
    // Heliocentric snapshot -> barycentric energy, Newtonian.
    double M = Ephem::SunGM();
    glm::dvec3 R(0.0), V(0.0);
    for (int i = 0; i < Ephem::kBodies; ++i) {
        M += Ephem::PlanetGM(i);
        R += Ephem::PlanetGM(i) * h[static_cast<size_t>(i)].r;
        V += Ephem::PlanetGM(i) * h[static_cast<size_t>(i)].v;
    }
    std::vector<glm::dvec3> r{-R / M}, v{-V / M};
    std::vector<double> m{Ephem::SunGM()};
    for (int i = 0; i < Ephem::kBodies; ++i) {
        r.push_back(r[0] + h[static_cast<size_t>(i)].r);
        v.push_back(v[0] + h[static_cast<size_t>(i)].v);
        m.push_back(Ephem::PlanetGM(i));
    }
    double E = 0.0;
    for (size_t i = 0; i < r.size(); ++i) {
        E += 0.5 * m[i] * glm::dot(v[i], v[i]);
        for (size_t j = i + 1; j < r.size(); ++j) E -= m[i] * m[j] / glm::length(r[i] - r[j]);
    }
    return E;
}
} // namespace

void testNBody() {
    const Ephem::Snapshot& x0 = Ephem::FittedInitialState();

    // Newtonian energy conservation over 100 years (RK4, 1/16 day).
    auto e = Ephem::Propagate(x0, {0.0, 36525.0}, Ephem::kStepDays, false);
    check("NB-1", "Newtonian energy drift over 100 years (relative)", 0.0, std::fabs(energy(e[1]) / energy(e[0]) - 1.0), 1e-10,
          "fraction", "RK4 step 1/16 day");

    // Step-size convergence at 50 years for Mercury (the hardest body). The
    // fit and the table use the same step, so this residual truncation
    // error is absorbed into the fitted initial state (NB-8 checks the result).
    auto a = Ephem::Propagate(x0, {18262.5}, Ephem::kStepDays), b = Ephem::Propagate(x0, {18262.5}, Ephem::kStepDays / 2.0);
    check("NB-2", "Mercury at +50 yr: step 1/16 d vs 1/32 d (angle)", 0.0,
          glm::length(a[0][0].r - b[0][0].r) / glm::length(b[0][0].r) * kArcsec, 0.1, "arcsec", "integration convergence");

    // General relativity: Mercury's perihelion advances 42.98"/century more
    // with the 1PN term than without (Einstein 1915; Clemence 1947).
    auto withGr = Ephem::Propagate(x0, {36525.0}, Ephem::kStepDays, true);
    auto noGr = Ephem::Propagate(x0, {36525.0}, Ephem::kStepDays, false);
    auto peri = [](const Ephem::State& s) {
        OrbitalElements el = Orbit::ElementsFromState(s.r, s.v, Ephem::SunGM() + Ephem::PlanetGM(Ephem::Mercury));
        return el.longAscNodeDeg + el.argPeriapsisDeg;
    };
    double dPeri = std::remainder(peri(withGr[0][0]) - peri(noGr[0][0]), 360.0) * 3600.0;
    check("NB-3", "Relativistic perihelion advance of Mercury per century", 42.98, dPeri, 1.0, "arcsec",
          "Einstein 1915 (42.98\"/cy)");

    // Interpolated table vs direct integration at an off-grid time.
    const Ephem::Table& t = Ephem::Shared();
    const double tq = 9876.54321; // 2027-01-15, between samples
    auto direct = Ephem::Propagate(x0, {tq});
    double worstKm = 0.0;
    for (int i = 0; i < Ephem::kBodies; ++i)
        worstKm = std::max(worstKm, glm::length(t.position(i, tq) - direct[0][static_cast<size_t>(i)].r) * kAuKm);
    check("NB-4", "Table interpolation vs direct integration, worst body (5 km = 0.02\" at Mercury)", 0.0, worstKm, 5.0, "km",
          "quintic Hermite, 4-day samples");
    double vErr = glm::length(t.velocity(Ephem::Mercury, tq) - direct[0][0].v) / glm::length(direct[0][0].v);
    check("NB-5", "Table velocity (Mercury) vs direct integration", 0.0, vErr, 1e-6, "fraction", "quintic Hermite derivative");

    // Earth-Moon: the geocenter sits <= 4,700 km from the barycenter.
    double maxOff = 0.0, minMoon = 1e9, maxMoon = 0.0;
    for (int d = 0; d < 400; ++d) {
        maxOff = std::max(maxOff, glm::length(Ephem::EarthFromBarycenter(glm::dvec3(0.0), d * 1.0)) * kAuKm);
        double m = glm::length(Ephem::MoonGeocentric(d * 1.0)) * kAuKm;
        minMoon = std::min(minMoon, m);
        maxMoon = std::max(maxMoon, m);
    }
    check("NB-6", "Earth's offset from the Earth-Moon barycenter (max over a year, at apogee)", 4941.0, maxOff, 60.0, "km",
          "0.012150 x 406,700 km");
    check("NB-7", "Lunar distance range covers perigee and apogee", 1.0, (minMoon < 363000.0 && maxMoon > 404000.0) ? 1.0 : 0.0,
          0.0, "bool", "perigee ~356,500 km, apogee ~406,700 km");

    // Held-out agreement with Horizons (odd epochs, never used by the fit).
    std::vector<Obs> obs = loadObs();
    double worstHeld[Ephem::kBodies] = {}, worstTrain[Ephem::kBodies] = {};
    for (const Obs& o : obs) {
        glm::dvec3 p = t.position(o.body, o.day, true);
        double ang = glm::length(p - o.au) / glm::length(o.au) * kArcsec;
        double& w = o.epoch % 2 ? worstHeld[o.body] : worstTrain[o.body];
        w = std::max(w, ang);
    }
    // Thresholds: 1" everywhere (Standish Table 1 achieves 18-553").
    for (int bdy = 0; bdy < Ephem::kBodies; ++bdy) {
        char id[16], what[128];
        std::snprintf(id, sizeof id, "NB-%d", 8 + bdy);
        std::snprintf(what, sizeof what, "%s vs Horizons, worst held-out epoch 1952-2048 (training worst %.3f\")", kNames[bdy],
                      worstTrain[bdy]);
        check(id, what, 0.0, worstHeld[bdy], 1.0, "arcsec", "JPL Horizons DE441");
    }
}

// PH group: exoplanet orbital phase from transit / periastron times.
#include "Dataset.h"
#include "KeplerOrbit.h"
#include <cstdio>
#include <filesystem>

namespace {
// Angle (deg) between a planet's position and the observer direction. With
// the node at 0, the line of sight in the orbit frame is (0, cos i, sin i).
double losAngleDeg(const KeplerOrbit& k, double day) {
    const OrbitalElements& el = k.elements();
    const double i = el.inclinationDeg * 3.14159265358979323846 / 180.0;
    glm::dvec3 los(0.0, std::cos(i), std::sin(i)), p = glm::normalize(k.positionAtTime(day));
    return std::acos(std::clamp(glm::dot(p, los), -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
}
} // namespace

void testPhases() {
    // TRAPPIST-1 b: T0 = BJD 2457322.51736, P = 1.51087081 d (Gillon et al. 2017).
    OrbitalElements b;
    b.semiMajorAxisAU = 0.01154;
    b.periodDays = 1.51087081;
    b.inclinationDeg = 89.56;
    b.argPeriapsisDeg = 90.0;
    const double t0 = 2457322.51736 - 2451545.0;
    b.meanAnomalyAtEpochDeg = OrbitPhase::MeanAnomalyFromTransit(t0, b.periodDays, 0.0, 90.0);
    KeplerOrbit kb(b);
    check("PH-1", "TRAPPIST-1 b sits on the line of sight at its published transit", 0.0, losAngleDeg(kb, t0), 0.5, "deg",
          "Gillon et al. 2017 (T0, P)");
    check("PH-2", "... and again 1,000 orbits later", 0.0, losAngleDeg(kb, t0 + 1000.0 * b.periodDays), 0.5, "deg",
          "periodicity");
    check("PH-3", "... and half an orbit later it is behind the star", 180.0, losAngleDeg(kb, t0 + 0.5 * b.periodDays), 1.0,
          "deg", "secondary eclipse geometry");

    // Eccentric orbit: conjunction requires f = 90 deg - omega, not M = 0.
    OrbitalElements e = b;
    e.eccentricity = 0.4;
    e.argPeriapsisDeg = 30.0;
    e.meanAnomalyAtEpochDeg = OrbitPhase::MeanAnomalyFromTransit(t0, e.periodDays, 0.4, 30.0);
    check("PH-4", "Eccentric orbit (e = 0.4, omega = 30 deg) transits at the given time", 0.0, losAngleDeg(KeplerOrbit(e), t0),
          0.5, "deg", "Winn 2010, eq. 6");

    // Periastron epoch: distance is a(1 - e) there.
    e.meanAnomalyAtEpochDeg = OrbitPhase::MeanAnomalyFromPeriastron(t0, e.periodDays);
    check("PH-5", "At the periastron epoch the distance is a(1 - e)", 0.01154 * 0.6,
          glm::length(KeplerOrbit(e).positionAtTime(t0 + 37.0 * e.periodDays)), 1e-9, "AU", "definition of periastron");

    // Through the real loader: a pl_tranmid row gets a Transit phase; one without stays Unknown.
    const std::string path = (std::filesystem::temp_directory_path() / "exosim_ph_test.json").string();
    {
        std::FILE* f = std::fopen(path.c_str(), "w");
        if (f) {
            std::fputs(R"([{"pl_name":"T b","hostname":"T","pl_orbper":1.51087081,"pl_orbsmax":0.01154,"pl_orbincl":89.56,
                          "pl_tranmid":2457322.51736},
                         {"pl_name":"U b","hostname":"U","pl_orbper":10.0,"pl_orbsmax":0.1}])",
                       f);
            std::fclose(f);
        }
    }
    std::vector<PlanetRecord> rows;
    bool ok = Dataset::LoadFromFile(path, rows);
    std::remove(path.c_str());
    double got = NAN;
    if (ok && rows.size() == 2 && rows[0].phaseSource == PhaseSource::Transit && rows[1].phaseSource == PhaseSource::Unknown)
        got = losAngleDeg(KeplerOrbit(rows[0].elements), t0);
    check("PH-6", "Loader: pl_tranmid -> transit-phased orbit; no epoch -> Unknown", 0.0, got, 0.5, "deg",
          "Dataset::LoadFromFile");
}

// BH group: light bending around Sgr A* (src/BlackHole.*, twin of the shader).
#include "BlackHole.h"

void testBlackHole() {
    using namespace BlackHole;
    // Rays from far away, offset by impact parameter b, aimed along +x.
    auto captured = [](double b) {
        return TraceRay(glm::dvec3(-500.0, 0.0, b), glm::dvec3(1.0, 0.0, 0.0), 1000.0, 20000).outcome == Outcome::Captured;
    };
    double lo = 2.0, hi = 3.2; // captured at lo, escapes at hi
    for (int i = 0; i < 40; ++i) {
        double mid = 0.5 * (lo + hi);
        (captured(mid) ? lo : hi) = mid;
    }
    check("BH-1", "Critical impact parameter (shadow edge) from traced rays", kCriticalImpactParameter, lo, 0.01, "r_s",
          "Schwarzschild: 3 sqrt(3)/2 r_s");
    // Weak field: deflection 2 r_s / b (= 4GM/(c^2 b)), Einstein 1915 / Eddington 1919.
    const double b = 400.0;
    Trace far = TraceRay(glm::dvec3(-40000.0, 0.0, b), glm::dvec3(1.0, 0.0, 0.0), 80000.0, 200000);
    double defl = std::atan2(-far.finalDir.z, far.finalDir.x);
    check("BH-2", "Weak-field light deflection at b = 400 r_s vs 2 r_s / b", 2.0 / b, defl, 0.03 * 2.0 / b, "rad",
          "Einstein 1915 (first order; 2nd-order terms < 1%)");
    // Rays that come near the photon sphere wind around it before escaping.
    Trace grazing = TraceRay(glm::dvec3(-500.0, 0.0, kCriticalImpactParameter + 0.002), glm::dvec3(1.0, 0.0, 0.0), 1000.0, 20000);
    check("BH-3", "A ray grazing the shadow edge skims the photon sphere (closest approach)", kPhotonSphereRadius,
          grazing.minRadius, 0.05, "r_s", "photon sphere at 1.5 r_s");
    check("BH-4", "Sgr A* shadow diameter seen from Earth vs EHT ring", kEhtRingDiameterMicroArcsec,
          SgrAShadowDiameterMicroArcsec(), kEhtRingErrorMicroArcsec + 2.5, "micro-arcsec",
          "EHT Collaboration 2022 (51.8 +- 2.3 uas); M = 4.297e6 Msun, d = 8.178 kpc");
    check("BH-5", "Sgr A* Schwarzschild radius", 0.0848, SgrASchwarzschildRadiusKm() / 1.495978707e8, 0.0005, "AU",
          "2GM/c^2, M = 4.297e6 Msun (GRAVITY 2022)");
}
