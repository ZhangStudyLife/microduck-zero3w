#include "wire.hpp"
#include <algorithm>
#include <cmath>
namespace microduck::bridge {
namespace {
using Vec = std::array<float, 3>;
Vec cross(const Vec& a, const Vec& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
float dot(const Vec& a, const Vec& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
Vec unit(Vec v) {
    auto norm = std::sqrt(dot(v, v));
    wire::require(norm > .95f && norm < 1.05f, "need a unit gravity vector");
    for (auto& x : v)
        x /= norm;
    return v;
}
} // namespace
Body body(const Imu& imu, const std::array<float, 4>& q) {
    wire::require(imu.valid(), "no fresh attitude");
    Vec xyz{q[1], q[2], q[3]};
    const auto norm = dot(xyz, xyz) + q[0] * q[0];
    wire::require(std::fabs(norm - 1) < .001f, "need a unit mounting quaternion");
    auto rotate = [&](Vec v) {
        const auto a = cross(xyz, v), b = cross(xyz, a);
        for (unsigned i = 0; i < 3; i++)
            v[i] += 2 * (q[0] * a[i] + b[i]) / norm;
        return v;
    };
    return {rotate(imu.gyro_rad_s), rotate(imu.gravity)};
}
std::array<float, 4> mounting(const Vec& level, const Vec& raised) {
    Vec z = unit(level), up = unit(raised);
    for (auto& n : z)
        n = -n;
    float h = dot(up, z);
    Vec x{};
    for (unsigned i = 0; i < 3; i++)
        x[i] = h * z[i] - up[i];
    float len = std::sqrt(dot(x, x));
    wire::require(len >= .35f && h <= .001f, "raise the nose 21 to 90 degrees without roll");
    for (auto& v : x)
        v /= len;
    auto y = cross(z, x);
    // Largest diagonal of 4 qq^T is stable even for a half turn.
    std::array<std::array<float, 4>, 4> outer{
        {{1 + x[0] + y[1] + z[2], z[1] - y[2], x[2] - z[0], y[0] - x[1]},
         {z[1] - y[2], 1 + x[0] - y[1] - z[2], x[1] + y[0], x[2] + z[0]},
         {x[2] - z[0], x[1] + y[0], 1 - x[0] + y[1] - z[2], y[2] + z[1]},
         {y[0] - x[1], x[2] + z[0], y[2] + z[1], 1 - x[0] - y[1] + z[2]}}};
    unsigned k = 0;
    for (unsigned i = 1; i < 4; i++)
        if (outer[i][i] > outer[k][k])
            k = i;
    float d = 2 * std::sqrt(outer[k][k]);
    auto q = outer[k];
    for (auto& v : q)
        v /= d;
    return q;
}
} // namespace microduck::bridge
