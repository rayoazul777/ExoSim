#include "scene/BlackHoleScene.h"
#include "app/AppContext.h"
#include "Renderer.h"

#include <cmath>

void RenderBlackHoleScene(AppContext& ctx) {
    const BlackHoleView& b = ctx.view.blackHole;
    BlackHoleParams p;
    const double cp = std::cos(b.pitch), sp = std::sin(b.pitch);
    const glm::dvec3 eye = b.distance * glm::dvec3(cp * std::sin(b.yaw), sp, cp * std::cos(b.yaw));
    const glm::dvec3 fwd = -glm::normalize(eye);
    const glm::dvec3 right = glm::normalize(glm::cross(fwd, glm::dvec3(0.0, 1.0, 0.0)));
    const glm::dvec3 up = glm::cross(right, fwd);
    p.camPos = glm::vec3(eye);
    p.camForward = glm::vec3(fwd);
    p.camRight = glm::vec3(right);
    p.camUp = glm::vec3(up);
    // Narrower field when far away, so the hole stays a similar size on screen.
    p.tanHalfFov =
        static_cast<float>(std::tan(0.5 * std::clamp(70.0 * 24.0 / (b.distance + 10.0), 18.0, 75.0) * 3.14159265 / 180.0));
    p.aspect = static_cast<float>(ctx.width) / static_cast<float>(ctx.height > 0 ? ctx.height : 1);
    p.timeRs = static_cast<float>(std::fmod(b.timeRs, 1.0e5));
    p.doppler = b.doppler;
    p.showDisk = b.showDisk;
    ctx.renderer.renderBlackHole(p);
}
