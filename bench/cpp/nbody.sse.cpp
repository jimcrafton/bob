// The Computer Language Benchmarks Game, n-body C++ g++ #3
// (Mark C. Lewis, Chad Whipkey, Branimir Maksimovic, Vaclav Zeman), ported to MSVC:
// GCC's vector operators on __m128d become _mm_*_pd calls, __attribute__((aligned)) becomes alignas.
// The step count and the checksum exit code match bench/programs/nbody.bob.
#include <array>
#include <cmath>
#include <cstdint>
#include <immintrin.h>

namespace {

constexpr double pi = 3.141592653589793;
constexpr double solarMass = 4 * pi * pi;
constexpr double daysPerYear = 365.24;
constexpr int steps = 5000000;

struct Body {
    double x, y, z, filler, vx, vy, vz, mass;
};

Body planet(double x, double y, double z, double vx, double vy, double vz, double mass)
{
    return Body{x, y, z, 0.0, vx * daysPerYear, vy * daysPerYear, vz * daysPerYear, mass * solarMass};
}

class NBodySystem {
public:
    NBodySystem()
        : bodies_{{Body{0, 0, 0, 0, 0, 0, 0, solarMass},
                   planet(4.84143144246472090e+00, -1.16032004402742839e+00, -1.03622044471123109e-01, 1.66007664274403694e-03,
                          7.69901118419740425e-03, -6.90460016972063023e-05, 9.54791938424326609e-04),
                   planet(8.34336671824457987e+00, 4.12479856412430479e+00, -4.03523417114321381e-01, -2.76742510726862411e-03,
                          4.99852801234917238e-03, 2.30417297573763929e-05, 2.85885980666130812e-04),
                   planet(1.28943695621391310e+01, -1.51111514016986312e+01, -2.23307578892655734e-01, 2.96460137564761618e-03,
                          2.37847173959480950e-03, -2.96589568540237556e-05, 4.36624404335156298e-05),
                   planet(1.53796971148509165e+01, -2.59193146099879641e+01, 1.79258772950371181e-01, 2.68067772490389322e-03,
                          1.62824170038242295e-03, -9.51592254519715870e-05, 5.15138902046611451e-05)}}
    {
        double px = 0.0;
        double py = 0.0;
        double pz = 0.0;
        for (const Body& b : bodies_) {
            px += b.vx * b.mass;
            py += b.vy * b.mass;
            pz += b.vz * b.mass;
        }
        bodies_[0].vx = -px / solarMass;
        bodies_[0].vy = -py / solarMass;
        bodies_[0].vz = -pz / solarMass;
    }

    void advance(double dt)
    {
        constexpr unsigned n = (count - 1) * count / 2;
        struct alignas(16) R {
            double dx, dy, dz, filler;
        };
        alignas(16) R r[n + 1];
        alignas(16) double mag[n + 1];

        for (unsigned i = 0, k = 0; i < count - 1; ++i) {
            for (unsigned j = i + 1; j < count; ++j, ++k) {
                r[k].dx = bodies_[i].x - bodies_[j].x;
                r[k].dy = bodies_[i].y - bodies_[j].y;
                r[k].dz = bodies_[i].z - bodies_[j].z;
            }
        }

        for (unsigned i = 0; i < n; i += 2) {
            __m128d dx = _mm_loadh_pd(_mm_load_sd(&r[i].dx), &r[i + 1].dx);
            __m128d dy = _mm_loadh_pd(_mm_load_sd(&r[i].dy), &r[i + 1].dy);
            __m128d dz = _mm_loadh_pd(_mm_load_sd(&r[i].dz), &r[i + 1].dz);
            __m128d dSquared = _mm_add_pd(_mm_add_pd(_mm_mul_pd(dx, dx), _mm_mul_pd(dy, dy)), _mm_mul_pd(dz, dz));
            __m128d distance = _mm_cvtps_pd(_mm_rsqrt_ps(_mm_cvtpd_ps(dSquared)));
            for (unsigned j = 0; j < 2; ++j) {
                distance = _mm_sub_pd(_mm_mul_pd(distance, _mm_set1_pd(1.5)),
                                      _mm_mul_pd(_mm_mul_pd(_mm_mul_pd(_mm_set1_pd(0.5), dSquared), distance), _mm_mul_pd(distance, distance)));
            }
            __m128d dmag = _mm_mul_pd(_mm_div_pd(_mm_set1_pd(dt), dSquared), distance);
            _mm_store_pd(&mag[i], dmag);
        }

        for (unsigned i = 0, k = 0; i < count - 1; ++i) {
            Body& iBody = bodies_[i];
            for (unsigned j = i + 1; j < count; ++j, ++k) {
                iBody.vx -= r[k].dx * bodies_[j].mass * mag[k];
                iBody.vy -= r[k].dy * bodies_[j].mass * mag[k];
                iBody.vz -= r[k].dz * bodies_[j].mass * mag[k];
                bodies_[j].vx += r[k].dx * iBody.mass * mag[k];
                bodies_[j].vy += r[k].dy * iBody.mass * mag[k];
                bodies_[j].vz += r[k].dz * iBody.mass * mag[k];
            }
        }

        for (Body& b : bodies_) {
            b.x += dt * b.vx;
            b.y += dt * b.vy;
            b.z += dt * b.vz;
        }
    }

    double energy() const
    {
        double e = 0.0;
        for (unsigned i = 0; i < count; ++i) {
            const Body& a = bodies_[i];
            e += 0.5 * a.mass * (a.vx * a.vx + a.vy * a.vy + a.vz * a.vz);
            for (unsigned j = i + 1; j < count; ++j) {
                const Body& b = bodies_[j];
                double dx = a.x - b.x;
                double dy = a.y - b.y;
                double dz = a.z - b.z;
                e -= (a.mass * b.mass) / std::sqrt(dx * dx + dy * dy + dz * dz);
            }
        }
        return e;
    }

private:
    static constexpr unsigned count = 5;
    std::array<Body, count> bodies_;
};

int64_t nanoEnergy(double e)
{
    return static_cast<int64_t>(-e * 1.0e9 + 0.5);
}

}

int main()
{
    NBodySystem system;
    int64_t before = nanoEnergy(system.energy());
    for (int i = 0; i < steps; ++i) {
        system.advance(0.01);
    }
    int64_t after = nanoEnergy(system.energy());
    return static_cast<int>((before * 31 + after) % 1000003);
}
