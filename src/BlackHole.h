#pragma once
#include <glm/glm.hpp>

// Light paths around a non-spinning (Schwarzschild) black hole, in units of
// the Schwarzschild radius r_s = 2GM/c^2 (r_s = 1, c = 1, GM = 1/2).
//
// A photon's spatial path obeys, exactly,
//     d^2x/ds^2 = -(3/2) h^2 x / |x|^5,     h = |x cross dx/ds| (conserved)
// (the Binet equation u'' + u = (3/2) u^2 rewritten in Cartesian form), so
// rays can be traced with an ordinary ODE step. The GPU shader that draws
// the black hole (Renderer kBlackHoleFS) uses this same integrator and step
// rule; this C++ twin is what the BH tests check.
namespace BlackHole {

constexpr double kCriticalImpactParameter = 2.598076211353316; // 3 sqrt(3) / 2 r_s: the shadow's edge
constexpr double kPhotonSphereRadius = 1.5;
constexpr double kIscoRadius = 3.0; // innermost stable circular orbit

// Sgr A*: mass and distance (GRAVITY Collaboration 2019/2022) and the EHT ring.
constexpr double kSgrAMassSolar = 4.297e6;
constexpr double kSgrADistancePc = 8178.0;
constexpr double kEhtRingDiameterMicroArcsec = 51.8, kEhtRingErrorMicroArcsec = 2.3; // EHT 2022, Paper I
double SgrASchwarzschildRadiusKm();
// Diameter of the shadow (photon-capture) edge seen from Earth, micro-arcseconds.
double SgrAShadowDiameterMicroArcsec();

enum class Outcome { Captured, Escaped, MaxSteps };

struct Trace {
    Outcome outcome = Outcome::MaxSteps;
    glm::dvec3 finalPos{0.0}, finalDir{0.0};
    int steps = 0;
    double minRadius = 1e30;
    // First crossing of the y = 0 plane (the disk plane), if any.
    bool crossedPlane = false;
    glm::dvec3 planeHit{0.0};
};

// Step size along the ray: small near the hole, large far away (the same
// rule as the shader).
double StepSize(double r);
// Traces a ray from `origin` in direction `dir` until it falls inside the
// horizon (r < 1), escapes beyond `escapeRadius` heading outward, or runs
// out of steps.
Trace TraceRay(const glm::dvec3& origin, const glm::dvec3& dir, double escapeRadius = 60.0, int maxSteps = 600);

} // namespace BlackHole
