#include "BlackHole.h"

#include <algorithm>
#include <cmath>

namespace BlackHole {

double SgrASchwarzschildRadiusKm() {
    // r_s = 2 G M_sun / c^2 = 2.953250 km per solar mass (IAU nominal GM_sun).
    return 2.953250077 * kSgrAMassSolar;
}

double SgrAShadowDiameterMicroArcsec() {
    const double pcKm = 3.0856775814913673e13;
    const double radians = 2.0 * kCriticalImpactParameter * SgrASchwarzschildRadiusKm() / (kSgrADistancePc * pcKm);
    return radians * 206264.80624709636 * 1e6;
}

double StepSize(double r) { return std::clamp(0.06 * r * r / (r + 2.0), 0.01, 1.5); }

Trace TraceRay(const glm::dvec3& origin, const glm::dvec3& dir, double escapeRadius, int maxSteps) {
    Trace t;
    glm::dvec3 x = origin, v = glm::normalize(dir);
    const glm::dvec3 L = glm::cross(x, v);
    const double h2 = glm::dot(L, L);
    auto accel = [h2](const glm::dvec3& p) {
        const double r2 = glm::dot(p, p);
        return -1.5 * h2 * p / (r2 * r2 * std::sqrt(r2));
    };
    // Velocity Verlet (symplectic, 2nd order; one acceleration per step).
    glm::dvec3 a = accel(x);
    for (int i = 0; i < maxSteps; ++i) {
        const double r = glm::length(x);
        t.minRadius = std::min(t.minRadius, r);
        if (r < 1.0) {
            t.outcome = Outcome::Captured;
            break;
        }
        if (r > escapeRadius && glm::dot(x, v) > 0.0) {
            t.outcome = Outcome::Escaped;
            break;
        }
        const double ds = StepSize(r);
        const glm::dvec3 xNew = x + v * ds + 0.5 * a * ds * ds;
        const glm::dvec3 aNew = accel(xNew);
        v += 0.5 * (a + aNew) * ds;
        if (!t.crossedPlane && (x.y > 0.0) != (xNew.y > 0.0)) {
            const double f = x.y / (x.y - xNew.y);
            t.crossedPlane = true;
            t.planeHit = x + f * (xNew - x);
        }
        x = xNew;
        a = aNew;
        t.steps = i + 1;
    }
    t.finalPos = x;
    t.finalDir = glm::normalize(v);
    return t;
}

} // namespace BlackHole
