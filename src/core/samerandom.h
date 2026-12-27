// Random numbers that are the same on every platform. The engines of <random> (std::mt19937) are defined exactly by
// the standard, the distributions are not: std::normal_distribution and std::uniform_real_distribution give other
// numbers with libstdc++, libc++ and MSVC. These two take the engine's 32-bit output and are the same everywhere.
#pragma once

#include <cmath>
#include <cstdint>

namespace echem {

// uniform in [0, 1), 53 bits from two 32-bit draws
template <class G> double unitRandom(G &g) {
    const std::uint64_t a = std::uint64_t(g()) & 0xffffffffu, b = std::uint64_t(g()) & 0xffffffffu;
    return double((a >> 5) * 67108864u + (b >> 6)) / 9007199254740992.0;
}

class UniformReal {
public:
    explicit UniformReal(double a = 0, double b = 1) : m_a(a), m_b(b) {}
    template <class G> double operator()(G &g) { return m_a + (m_b - m_a) * unitRandom(g); }

private:
    double m_a, m_b;
};

// Box-Muller; the second value of each pair is kept for the next call
class Normal {
public:
    explicit Normal(double mean = 0, double sd = 1) : m_mean(mean), m_sd(sd) {}
    template <class G> double operator()(G &g) {
        if (m_have) {
            m_have = false;
            return m_mean + m_sd * m_next;
        }
        const double u = 1.0 - unitRandom(g), v = unitRandom(g);   // u in (0, 1]
        const double r = std::sqrt(-2.0 * std::log(u)), t = 6.283185307179586 * v;
        m_next = r * std::sin(t), m_have = true;
        return m_mean + m_sd * r * std::cos(t);
    }

private:
    double m_mean, m_sd, m_next = 0;
    bool m_have = false;
};

}  // namespace echem
