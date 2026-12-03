#pragma once
#include <array>
#include <vector>
#include <glm/glm.hpp>

// N-body planetary ephemeris: the Sun and eight planets (Earth and Moon as
// their barycenter) integrated in double precision, with the Sun's
// first-order general-relativistic correction (Mercury's 43"/century).
// Initial conditions at J2000 are FITTED to JPL Horizons (DE441) positions
// by tools/fit_ephemeris (least squares on half the 1950-2050 epochs; the
// other half validates, test group NB).
//
// Frame and units: heliocentric, ecliptic and mean equinox of J2000, AU and
// AU/day, time as days from J2000.0 (TDB) - the same as KeplerOrbit.
namespace Ephem {

enum Body { Mercury = 0, Venus, EarthMoon, Mars, Jupiter, Saturn, Uranus, Neptune, kBodies };

struct State {
    glm::dvec3 r{0.0}, v{0.0};
    glm::dvec3 a{0.0}; // heliocentric acceleration (filled for Table samples only)
};
using Snapshot = std::array<State, kBodies>; // heliocentric

// GM in AU^3/day^2 (DE440 values; planets include their satellites).
double SunGM();
double PlanetGM(int body);

// Heliocentric J2000 initial states produced by the fit (EphemerisFit.inc).
const Snapshot& FittedInitialState();

// Propagates `initial` (heliocentric, at J2000) to each requested time
// (days from J2000, any order) with fixed-step RK4 of `stepDays`.
// Returns heliocentric states in the order requested.
// RK4 needs ~1/16 day for Mercury: at 0.5 day it drifts ~1,700" in 50 years,
// at 1/16 day < 0.1" (test NB-2).
constexpr double kStepDays = 1.0 / 16.0;
std::vector<Snapshot> Propagate(const Snapshot& initial, const std::vector<double>& days, double stepDays = kStepDays,
                                bool relativity = true);

// Geocentric Moon position (AU), low-precision series (Meeus ch. 47, main
// terms; ~0.3 deg), rotated to the J2000 ecliptic. Used only to turn the
// Earth-Moon barycenter into the Earth's position (offset <= 4,700 km).
glm::dvec3 MoonGeocentric(double days);
// Earth's heliocentric position from the barycenter's.
glm::dvec3 EarthFromBarycenter(const glm::dvec3& emb, double days);

// A precomputed table over a span: quintic Hermite interpolation of
// position, velocity and acceleration samples every 4 days (< 1 km
// interpolation error for Mercury; ~10 MB for 200 years).
class Table {
public:
    void build(const Snapshot& initial, double startDays, double endDays, double sampleDays = 4.0);
    bool covers(double days) const { return !m_samples.empty() && days >= m_start && days <= m_end; }
    // Heliocentric position / velocity. For EarthMoon, `earth=true` returns the Earth itself.
    glm::dvec3 position(int body, double days, bool earth = false) const;
    glm::dvec3 velocity(int body, double days) const;
    double start() const { return m_start; }
    double end() const { return m_end; }

private:
    double m_start = 0.0, m_end = 0.0, m_step = 4.0;
    std::vector<Snapshot> m_samples;
};

// The app's shared table, 1900-2100. StartBuilding() integrates it on a
// background thread (~1-2 s); until it is ready, SharedIfReady() returns
// nullptr and callers fall back to Standish's elements. Shared() blocks
// until ready (tests, headless tools).
void StartBuilding();
const Table* SharedIfReady();
const Table& Shared();
constexpr double kSharedStartDays = -36525.0, kSharedEndDays = 36525.0; // 1900.0 - 2100.0

} // namespace Ephem
