// Shield OS - Python: the modules that come with it (math, random, time, sys, os, json, string, functools,
// itertools). The system is reached only through the Host.
#include "core.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <ctime>
#include <limits>

namespace py {

namespace {

struct ModBuilder {
    Interp &in;
    std::shared_ptr<ModuleO> m;
    ModBuilder(Interp &i, const std::string &name) : in(i), m(std::make_shared<ModuleO>(name)) { m->scope->vars["__name__"] = in.mk_str(name); }
    void fn(const char *name, Native f) { m->scope->vars[name] = in.mk_builtin(name, std::move(f)); }
    void val(const char *name, V v) { m->scope->vars[name] = std::move(v); }
};

void count_args(Interp &in, Args &a, size_t lo, size_t hi, const char *name) {
    if (a.pos.size() < lo || a.pos.size() > hi) {
        std::string want = lo == hi ? std::to_string(lo) : "from " + std::to_string(lo) + " to " + std::to_string(hi);
        in.type_error(std::string(name) + "() takes " + want + " argument" + (lo == 1 && hi == 1 ? "" : "s") + " (" + std::to_string(a.pos.size()) + " given)");
    }
}

V arg_or(Args &a, size_t i, const char *kw, V def) {
    if (kw)
        if (V v = a.kwarg(kw)) return v;
    return i < a.pos.size() ? a.pos[i] : def;
}

// ================= math =================

V math_module(Interp &in) {
    ModBuilder b(in, "math");
    b.val("pi", in.mk_float(M_PI));
    b.val("e", in.mk_float(M_E));
    b.val("tau", in.mk_float(2 * M_PI));
    b.val("inf", in.mk_float(INFINITY));
    b.val("nan", in.mk_float(NAN));
    auto f1 = [&](const char *name, double (*f)(double), bool (*domain)(double)) {
        b.fn(name, [name, f, domain](Interp &in, Args &a) {
            count_args(in, a, 1, 1, name);
            double x = in.to_float(a.pos[0]);
            if (domain && !domain(x)) in.raise("ValueError", "math domain error");
            double r = f(x);
            if (std::isinf(r) && std::isfinite(x)) in.raise("OverflowError", "math range error");
            return in.mk_float(r);
        });
    };
    f1("sqrt", [](double x) { return std::sqrt(x); }, [](double x) { return x >= 0 || std::isnan(x); });
    f1("exp", [](double x) { return std::exp(x); }, nullptr);
    f1("expm1", [](double x) { return std::expm1(x); }, nullptr);
    f1("log2", [](double x) { return std::log2(x); }, [](double x) { return x > 0 || std::isnan(x); });
    f1("log10", [](double x) { return std::log10(x); }, [](double x) { return x > 0 || std::isnan(x); });
    f1("log1p", [](double x) { return std::log1p(x); }, [](double x) { return x > -1 || std::isnan(x); });
    f1("sin", [](double x) { return std::sin(x); }, [](double x) { return !std::isinf(x); });
    f1("cos", [](double x) { return std::cos(x); }, [](double x) { return !std::isinf(x); });
    f1("tan", [](double x) { return std::tan(x); }, [](double x) { return !std::isinf(x); });
    f1("asin", [](double x) { return std::asin(x); }, [](double x) { return (x >= -1 && x <= 1) || std::isnan(x); });
    f1("acos", [](double x) { return std::acos(x); }, [](double x) { return (x >= -1 && x <= 1) || std::isnan(x); });
    f1("atan", [](double x) { return std::atan(x); }, nullptr);
    f1("sinh", [](double x) { return std::sinh(x); }, nullptr);
    f1("cosh", [](double x) { return std::cosh(x); }, nullptr);
    f1("tanh", [](double x) { return std::tanh(x); }, nullptr);
    f1("asinh", [](double x) { return std::asinh(x); }, nullptr);
    f1("acosh", [](double x) { return std::acosh(x); }, [](double x) { return x >= 1 || std::isnan(x); });
    f1("atanh", [](double x) { return std::atanh(x); }, [](double x) { return (x > -1 && x < 1) || std::isnan(x); });
    f1("fabs", [](double x) { return std::fabs(x); }, nullptr);
    f1("erf", [](double x) { return std::erf(x); }, nullptr);
    f1("erfc", [](double x) { return std::erfc(x); }, nullptr);
    f1("gamma", [](double x) { return std::tgamma(x); }, [](double x) { return !(x <= 0 && std::floor(x) == x); });
    f1("lgamma", [](double x) { return std::lgamma(x); }, [](double x) { return !(x <= 0 && std::floor(x) == x); });
    f1("degrees", [](double x) { return x * 180.0 / M_PI; }, nullptr);
    f1("radians", [](double x) { return x * M_PI / 180.0; }, nullptr);
    b.fn("log", [](Interp &in, Args &a) {
        count_args(in, a, 1, 2, "log");
        double x = in.to_float(a.pos[0]);
        if (!(x > 0)) in.raise("ValueError", "math domain error");
        double r = std::log(x);
        if (a.pos.size() > 1) {
            double base = in.to_float(a.pos[1]);
            if (!(base > 0) || base == 1) in.raise(base == 1 ? "ZeroDivisionError" : "ValueError", base == 1 ? "float division by zero" : "math domain error");
            r /= std::log(base);
        }
        return in.mk_float(r);
    });
    b.fn("pow", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "pow");
        double x = in.to_float(a.pos[0]), y = in.to_float(a.pos[1]);
        if ((x == 0 && y < 0) || (x < 0 && std::floor(y) != y && std::isfinite(y))) in.raise("ValueError", "math domain error");
        double r = std::pow(x, y);
        if (std::isinf(r) && std::isfinite(x) && std::isfinite(y)) in.raise("OverflowError", "math range error");
        return in.mk_float(r);
    });
    b.fn("atan2", [](Interp &in, Args &a) { count_args(in, a, 2, 2, "atan2"); return in.mk_float(std::atan2(in.to_float(a.pos[0]), in.to_float(a.pos[1]))); });
    b.fn("copysign", [](Interp &in, Args &a) { count_args(in, a, 2, 2, "copysign"); return in.mk_float(std::copysign(in.to_float(a.pos[0]), in.to_float(a.pos[1]))); });
    b.fn("fmod", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "fmod");
        double y = in.to_float(a.pos[1]);
        if (y == 0) in.raise("ValueError", "math domain error");
        return in.mk_float(std::fmod(in.to_float(a.pos[0]), y));
    });
    b.fn("hypot", [](Interp &in, Args &a) {
        double s = 0;
        for (auto &x : a.pos) {
            double v = in.to_float(x);
            s += v * v;
        }
        return in.mk_float(std::sqrt(s));
    });
    b.fn("dist", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "dist");
        auto p = in.to_vec(a.pos[0]), q = in.to_vec(a.pos[1]);
        if (p.size() != q.size()) in.raise("ValueError", "both points must have the same number of dimensions");
        double s = 0;
        for (size_t i = 0; i < p.size(); i++) {
            double d = in.to_float(p[i]) - in.to_float(q[i]);
            s += d * d;
        }
        return in.mk_float(std::sqrt(s));
    });
    auto to_integer = [](Interp &in, double d, const char *) -> V {
        if (std::isnan(d)) in.raise("ValueError", "cannot convert float NaN to integer");
        if (std::isinf(d)) in.raise("OverflowError", "cannot convert float infinity to integer");
        if (std::fabs(d) >= 9.2e18) in.raise("OverflowError", "integer too large (this Python has no big integers)");
        return in.mk_int((int64_t)d);
    };
    b.fn("floor", [to_integer](Interp &in, Args &a) -> V {
        count_args(in, a, 1, 1, "floor");
        if (a.pos[0]->t == T::Int || a.pos[0]->t == T::Bool) return in.mk_int(in.to_int(a.pos[0]));
        if (V f = in.special(a.pos[0], "__floor__")) return in.call(f);
        return to_integer(in, std::floor(in.to_float(a.pos[0])), "floor");
    });
    b.fn("ceil", [to_integer](Interp &in, Args &a) -> V {
        count_args(in, a, 1, 1, "ceil");
        if (a.pos[0]->t == T::Int || a.pos[0]->t == T::Bool) return in.mk_int(in.to_int(a.pos[0]));
        if (V f = in.special(a.pos[0], "__ceil__")) return in.call(f);
        return to_integer(in, std::ceil(in.to_float(a.pos[0])), "ceil");
    });
    b.fn("trunc", [to_integer](Interp &in, Args &a) -> V {
        count_args(in, a, 1, 1, "trunc");
        if (a.pos[0]->t == T::Int || a.pos[0]->t == T::Bool) return in.mk_int(in.to_int(a.pos[0]));
        return to_integer(in, std::trunc(in.to_float(a.pos[0])), "trunc");
    });
    b.fn("modf", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "modf");
        double ip, fp = std::modf(in.to_float(a.pos[0]), &ip);
        return in.mk_tuple({in.mk_float(fp), in.mk_float(ip)});
    });
    b.fn("frexp", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "frexp");
        int e;
        double m = std::frexp(in.to_float(a.pos[0]), &e);
        return in.mk_tuple({in.mk_float(m), in.mk_int(e)});
    });
    b.fn("ldexp", [](Interp &in, Args &a) { count_args(in, a, 2, 2, "ldexp"); return in.mk_float(std::ldexp(in.to_float(a.pos[0]), (int)in.to_int(a.pos[1]))); });
    b.fn("isnan", [](Interp &in, Args &a) { count_args(in, a, 1, 1, "isnan"); return in.mk_bool(std::isnan(in.to_float(a.pos[0]))); });
    b.fn("isinf", [](Interp &in, Args &a) { count_args(in, a, 1, 1, "isinf"); return in.mk_bool(std::isinf(in.to_float(a.pos[0]))); });
    b.fn("isfinite", [](Interp &in, Args &a) { count_args(in, a, 1, 1, "isfinite"); return in.mk_bool(std::isfinite(in.to_float(a.pos[0]))); });
    b.fn("isclose", [](Interp &in, Args &a) {
        V rt = a.kwarg("rel_tol"), at = a.kwarg("abs_tol");
        count_args(in, a, 2, 2, "isclose");
        double x = in.to_float(a.pos[0]), y = in.to_float(a.pos[1]);
        double rel = rt ? in.to_float(rt) : 1e-9, abs_ = at ? in.to_float(at) : 0;
        if (x == y) return in.True;
        if (std::isinf(x) || std::isinf(y)) return in.False;
        double d = std::fabs(x - y);
        return in.mk_bool(d <= std::fabs(rel * y) || d <= std::fabs(rel * x) || d <= abs_);
    });
    b.fn("factorial", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "factorial");
        if (a.pos[0]->t == T::Float) in.type_error("'float' object cannot be interpreted as an integer");
        int64_t n = in.to_int(a.pos[0]);
        if (n < 0) in.raise("ValueError", "factorial() not defined for negative values");
        int64_t r = 1;
        for (int64_t i = 2; i <= n; i++)
            if (__builtin_mul_overflow(r, i, &r)) in.raise("OverflowError", "integer too large (this Python has no big integers)");
        return in.mk_int(r);
    });
    auto gcd2 = [](int64_t x, int64_t y) {
        x = x < 0 ? -x : x, y = y < 0 ? -y : y;
        while (y) {
            int64_t t = x % y;
            x = y, y = t;
        }
        return x;
    };
    b.fn("gcd", [gcd2](Interp &in, Args &a) {
        int64_t g = 0;
        for (auto &x : a.pos) g = gcd2(g, in.to_int(x));
        return in.mk_int(g);
    });
    b.fn("lcm", [gcd2](Interp &in, Args &a) {
        int64_t l = 1;
        for (auto &x : a.pos) {
            int64_t v = in.to_int(x);
            if (v == 0) return in.mk_int(0);
            int64_t g = gcd2(l, v);
            if (__builtin_mul_overflow(l / g, v < 0 ? -v : v, &l)) in.raise("OverflowError", "integer too large (this Python has no big integers)");
        }
        return in.mk_int(l);
    });
    b.fn("isqrt", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "isqrt");
        int64_t n = in.to_int(a.pos[0]);
        if (n < 0) in.raise("ValueError", "isqrt() argument must be nonnegative");
        int64_t r = (int64_t)std::sqrt((double)n);
        while (r > 0 && r > n / r) r--;
        while (r + 1 <= n / (r + 1)) r++;
        return in.mk_int(r);
    });
    auto comb_perm = [](bool comb) {
        return [comb](Interp &in, Args &a) -> V {
            count_args(in, a, 1, 2, comb ? "comb" : "perm");
            int64_t n = in.to_int(a.pos[0]), k = a.pos.size() > 1 && a.pos[1]->t != T::None ? in.to_int(a.pos[1]) : n;
            if (n < 0 || k < 0) in.raise("ValueError", "n must be a non-negative integer");
            if (k > n) return in.mk_int(0);
            if (comb && k > n - k) k = n - k;
            auto gcd = [](int64_t x, int64_t y) {
                while (y) {
                    int64_t t = x % y;
                    x = y, y = t;
                }
                return x;
            };
            int64_t r = 1;
            for (int64_t i = 0; i < k; i++) {
                int64_t f = n - i;
                if (comb) {  // r * f / (i + 1) is whole: divide first so nothing passes 64 bits without need
                    int64_t d = i + 1, g = gcd(r, d);
                    r /= g, d /= g;
                    f /= d;
                }
                if (__builtin_mul_overflow(r, f, &r)) in.raise("OverflowError", "integer too large (this Python has no big integers)");
            }
            return in.mk_int(r);
        };
    };
    b.fn("comb", comb_perm(true));
    b.fn("perm", comb_perm(false));
    b.fn("prod", [](Interp &in, Args &a) {
        V st = a.kwarg("start");
        count_args(in, a, 1, 1, "prod");
        V acc = st ? st : in.mk_int(1);
        for (auto &x : in.to_vec(a.pos[0])) acc = in.binop(O_MUL, acc, x);
        return acc;
    });
    b.fn("fsum", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "fsum");
        // Neumaier's compensated sum
        double s = 0, c = 0;
        for (auto &x : in.to_vec(a.pos[0])) {
            double v = in.to_float(x), t = s + v;
            c += std::fabs(s) >= std::fabs(v) ? (s - t) + v : (v - t) + s;
            s = t;
        }
        return in.mk_float(s + c);
    });
    return b.m;
}

// ================= random =================

double rand01(Interp &in) { return (double)(in.rng() >> 11) * (1.0 / 9007199254740992.0); }

int64_t randbelow(Interp &in, int64_t n) {
    if (n <= 0) in.raise("ValueError", "empty range for randrange()");
    std::uniform_int_distribution<int64_t> d(0, n - 1);
    return d(in.rng);
}

V random_module(Interp &in) {
    ModBuilder b(in, "random");
    b.fn("random", [](Interp &in, Args &a) { count_args(in, a, 0, 0, "random"); return in.mk_float(rand01(in)); });
    b.fn("uniform", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "uniform");
        double x = in.to_float(a.pos[0]), y = in.to_float(a.pos[1]);
        return in.mk_float(x + (y - x) * rand01(in));
    });
    b.fn("randint", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "randint");
        int64_t x = in.to_int(a.pos[0]), y = in.to_int(a.pos[1]);
        if (y < x) in.raise("ValueError", "empty range for randrange() (" + std::to_string(x) + ", " + std::to_string(y + 1) + ", " + std::to_string(y + 1 - x) + ")");
        std::uniform_int_distribution<int64_t> d(x, y);
        return in.mk_int(d(in.rng));
    });
    b.fn("randrange", [](Interp &in, Args &a) {
        count_args(in, a, 1, 3, "randrange");
        int64_t start = 0, stop, step = 1;
        if (a.pos.size() == 1) stop = in.to_int(a.pos[0]);
        else {
            start = in.to_int(a.pos[0]);
            stop = in.to_int(a.pos[1]);
            if (a.pos.size() > 2) step = in.to_int(a.pos[2]);
        }
        if (step == 0) in.raise("ValueError", "zero step for randrange()");
        int64_t n = step > 0 ? (stop - start + step - 1) / step : (start - stop - step - 1) / -step;
        return in.mk_int(start + step * randbelow(in, n));
    });
    b.fn("getrandbits", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "getrandbits");
        int64_t k = in.to_int(a.pos[0]);
        if (k < 0) in.raise("ValueError", "number of bits must be non-negative");
        if (k > 63) in.raise("OverflowError", "integer too large (this Python has no big integers)");
        return in.mk_int(k == 0 ? 0 : (int64_t)(in.rng() >> (64 - k)));
    });
    b.fn("choice", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "choice");
        int64_t n = in.len(a.pos[0]);
        if (n == 0) in.raise("IndexError", "Cannot choose from an empty sequence");
        return in.getitem(a.pos[0], in.mk_int(randbelow(in, n)));
    });
    b.fn("choices", [](Interp &in, Args &a) {
        V w = arg_or(a, 1, "weights", nullptr), cw = a.kwarg("cum_weights"), kv = a.kwarg("k");
        count_args(in, a, 1, 2, "choices");
        auto pop = in.to_vec(a.pos[0]);
        int64_t k = kv ? in.to_int(kv) : 1;
        std::vector<double> cum;
        if (cw && cw->t != T::None)
            for (auto &x : in.to_vec(cw)) cum.push_back(in.to_float(x));
        else if (w && w->t != T::None) {
            double s = 0;
            for (auto &x : in.to_vec(w)) cum.push_back(s += in.to_float(x));
        }
        if (!cum.empty() && cum.size() != pop.size()) in.raise("ValueError", "The number of weights does not match the population");
        if (pop.empty()) in.raise("IndexError", "Cannot choose from an empty population");
        std::vector<V> o;
        for (int64_t i = 0; i < k; i++) {
            if (cum.empty()) o.push_back(pop[randbelow(in, (int64_t)pop.size())]);
            else {
                double r = rand01(in) * cum.back();
                size_t j = std::upper_bound(cum.begin(), cum.end(), r) - cum.begin();
                o.push_back(pop[std::min(j, pop.size() - 1)]);
            }
        }
        return in.mk_list(o);
    });
    b.fn("shuffle", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "shuffle");
        if (a.pos[0]->t != T::List) in.type_error("shuffle() needs a list");
        auto &xs = lval(a.pos[0]);
        for (size_t i = xs.size(); i > 1; i--) std::swap(xs[i - 1], xs[randbelow(in, (int64_t)i)]);
        return in.None;
    });
    b.fn("sample", [](Interp &in, Args &a) {
        V kv = a.kwarg("counts");
        (void)kv;
        count_args(in, a, 2, 2, "sample");
        auto xs = in.to_vec(a.pos[0]);
        int64_t k = in.to_int(a.pos[1]);
        if (k < 0 || k > (int64_t)xs.size()) in.raise("ValueError", "Sample larger than population or is negative");
        for (int64_t i = 0; i < k; i++) std::swap(xs[i], xs[i + randbelow(in, (int64_t)xs.size() - i)]);
        xs.resize(k);
        return in.mk_list(xs);
    });
    b.fn("seed", [](Interp &in, Args &a) {
        count_args(in, a, 0, 2, "seed");
        if (a.pos.empty() || a.pos[0]->t == T::None) in.rng.seed(in.host.random_seed());
        else if (a.pos[0]->t == T::Int || a.pos[0]->t == T::Bool) in.rng.seed((uint64_t)in.to_int(a.pos[0]));
        else in.rng.seed((uint64_t)in.hash(a.pos[0]));
        return in.None;
    });
    auto gauss = [](Interp &in, Args &a) {
        double mu = a.pos.size() > 0 ? in.to_float(a.pos[0]) : 0, sigma = a.pos.size() > 1 ? in.to_float(a.pos[1]) : 1;
        std::normal_distribution<double> d(mu, sigma);
        return in.mk_float(d(in.rng));
    };
    b.fn("gauss", gauss);
    b.fn("normalvariate", gauss);
    return b.m;
}

// ================= time =================

V time_tuple(Interp &in, const struct tm &t) {
    return in.mk_tuple({in.mk_int(t.tm_year + 1900), in.mk_int(t.tm_mon + 1), in.mk_int(t.tm_mday), in.mk_int(t.tm_hour), in.mk_int(t.tm_min),
                        in.mk_int(t.tm_sec), in.mk_int((t.tm_wday + 6) % 7), in.mk_int(t.tm_yday + 1), in.mk_int(t.tm_isdst)});
}

struct tm tuple_time(Interp &in, const V &v) {
    auto xs = in.to_vec(v);
    if (xs.size() != 9) in.type_error("time tuple must have exactly 9 elements");
    struct tm t {};
    t.tm_year = (int)in.to_int(xs[0]) - 1900;
    t.tm_mon = (int)in.to_int(xs[1]) - 1;
    t.tm_mday = (int)in.to_int(xs[2]);
    t.tm_hour = (int)in.to_int(xs[3]);
    t.tm_min = (int)in.to_int(xs[4]);
    t.tm_sec = (int)in.to_int(xs[5]);
    t.tm_wday = (int)((in.to_int(xs[6]) + 1) % 7);
    t.tm_yday = (int)in.to_int(xs[7]) - 1;
    t.tm_isdst = (int)in.to_int(xs[8]);
    return t;
}

V time_module(Interp &in) {
    ModBuilder b(in, "time");
    b.fn("time", [](Interp &in, Args &) { return in.mk_float(in.host.now()); });
    b.fn("time_ns", [](Interp &in, Args &) { return in.mk_int((int64_t)(in.host.now() * 1e9)); });
    auto mono = [](Interp &in, Args &) { return in.mk_float(in.host.monotonic()); };
    b.fn("monotonic", mono);
    b.fn("perf_counter", mono);
    b.fn("process_time", mono);
    b.fn("monotonic_ns", [](Interp &in, Args &) { return in.mk_int((int64_t)(in.host.monotonic() * 1e9)); });
    b.fn("perf_counter_ns", [](Interp &in, Args &) { return in.mk_int((int64_t)(in.host.monotonic() * 1e9)); });
    b.fn("sleep", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "sleep");
        double s = in.to_float(a.pos[0]);
        if (s < 0) in.raise("ValueError", "sleep length must be non-negative");
        in.flush();
        double end = in.host.monotonic() + s;
        for (;;) {
            if (in.host.interrupted()) in.raise("KeyboardInterrupt", "");
            double left = end - in.host.monotonic();
            if (left <= 0) break;
            in.host.sleep(std::min(left, 0.1));
        }
        return in.None;
    });
    auto conv = [](bool local) {
        return [local](Interp &in, Args &a) -> V {
            count_args(in, a, 0, 1, local ? "localtime" : "gmtime");
            time_t t = a.pos.empty() || a.pos[0]->t == T::None ? (time_t)in.host.now() : (time_t)in.to_float(a.pos[0]);
            struct tm r {};
            if (local) localtime_r(&t, &r);
            else gmtime_r(&t, &r);
            return time_tuple(in, r);
        };
    };
    b.fn("localtime", conv(true));
    b.fn("gmtime", conv(false));
    b.fn("mktime", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "mktime");
        struct tm t = tuple_time(in, a.pos[0]);
        return in.mk_float((double)mktime(&t));
    });
    b.fn("strftime", [](Interp &in, Args &a) {
        count_args(in, a, 1, 2, "strftime");
        struct tm t {};
        if (a.pos.size() > 1) t = tuple_time(in, a.pos[1]);
        else {
            time_t now = (time_t)in.host.now();
            localtime_r(&now, &t);
        }
        std::string f = sval(a.pos[0]);
        if (f.empty()) return in.mk_str("");
        std::vector<char> buf(256 + f.size() * 8);
        size_t n = strftime(buf.data(), buf.size(), f.c_str(), &t);
        return in.mk_str(std::string(buf.data(), n));
    });
    b.fn("ctime", [](Interp &in, Args &a) {
        time_t t = a.pos.empty() || a.pos[0]->t == T::None ? (time_t)in.host.now() : (time_t)in.to_float(a.pos[0]);
        struct tm r {};
        localtime_r(&t, &r);
        char buf[64];
        strftime(buf, sizeof buf, "%a %b %e %H:%M:%S %Y", &r);
        return in.mk_str(buf);
    });
    return b.m;
}

// ================= sys =================

V stream(Interp &in, int fd) {
    V cls = in.mk_class("TextIOWrapper", {});
    auto *c = (ClassO *)cls.get();
    c->dict["__module__"] = in.mk_str("_io");
    c->dict["write"] = in.mk_builtin("write", [fd](Interp &in, Args &a) {
        if (a.pos.size() != 2 || a.pos[1]->t != T::Str) in.type_error("write() argument must be str");
        if (fd == 1) in.out(sval(a.pos[1]));
        else {
            in.flush();
            in.host.write_err(sval(a.pos[1]));
        }
        return in.mk_int((int64_t)((StrO *)a.pos[1].get())->chars());
    });
    c->dict["flush"] = in.mk_builtin("flush", [](Interp &in, Args &) { in.flush(); return in.None; });
    c->dict["readline"] = in.mk_builtin("readline", [](Interp &in, Args &) {
        in.flush();
        std::string line;
        if (!in.host.read_line(line)) return in.mk_str("");
        return in.mk_str(line + "\n");
    });
    c->dict["read"] = in.mk_builtin("read", [](Interp &in, Args &) {
        in.flush();
        std::string all, line;
        while (in.host.read_line(line)) all += line + "\n";
        return in.mk_str(all);
    });
    c->dict["readlines"] = in.mk_builtin("readlines", [](Interp &in, Args &) {
        in.flush();
        std::vector<V> o;
        std::string line;
        while (in.host.read_line(line)) o.push_back(in.mk_str(line + "\n"));
        return in.mk_list(o);
    });
    c->dict["isatty"] = in.mk_builtin("isatty", [](Interp &in, Args &) { return in.True; });
    c->dict["fileno"] = in.mk_builtin("fileno", [fd](Interp &in, Args &) { return in.mk_int(fd); });
    c->dict["__iter__"] = in.mk_builtin("__iter__", [](Interp &in, Args &) {
        return in.mk_iter([](Interp &in, V &out) {
            in.flush();
            std::string line;
            if (!in.host.read_line(line)) return false;
            out = in.mk_str(line + "\n");
            return true;
        }, "stdin_iterator");
    });
    return std::make_shared<InstO>(cls);
}

V sys_module(Interp &in) {
    ModBuilder b(in, "sys");
    std::vector<V> argv;
    for (auto &s : in.argv) argv.push_back(in.mk_str(s));
    if (argv.empty()) argv.push_back(in.mk_str(""));
    b.val("argv", in.mk_list(argv));
    b.val("version", in.mk_str(std::string(VERSION) + " (Shield OS, written from scratch)"));
    b.val("version_info", in.mk_tuple({in.mk_int(3), in.mk_int(12), in.mk_int(0), in.mk_str("final"), in.mk_int(0)}));
    b.val("platform", in.mk_str("shield"));
    b.val("byteorder", in.mk_str("little"));
    b.val("maxsize", in.mk_int(INT64_MAX));
    b.val("executable", in.mk_str("/usr/bin/python"));
    b.val("implementation", in.mk_str("shieldpython"));
    b.val("path", in.mk_list({in.mk_str(in.script_dir)}));
    b.val("stdout", stream(in, 1));
    b.val("stderr", stream(in, 2));
    b.val("stdin", stream(in, 0));
    b.fn("exit", [](Interp &in, Args &a) -> V {
        V e = in.mk_exc(in.exc["SystemExit"], a.pos);
        if (!a.pos.empty()) ((InstO *)e.get())->attrs["code"] = a.pos[0];
        throw PyErr{e};
    });
    b.fn("getrecursionlimit", [](Interp &in, Args &) { return in.mk_int(in.max_depth); });
    b.fn("setrecursionlimit", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "setrecursionlimit");
        int64_t n = in.to_int(a.pos[0]);
        if (n < 1) in.raise("ValueError", "recursion limit must be greater or equal than 1");
        in.max_depth = (int)std::min<int64_t>(n, 100000);
        return in.None;
    });
    b.fn("exc_info", [](Interp &in, Args &) {
        if (in.handling.empty()) return in.mk_tuple({in.None, in.None, in.None});
        V e = in.handling.back();
        return in.mk_tuple({in.type_of(e), e, in.None});
    });
    b.fn("getsizeof", [](Interp &in, Args &a) { count_args(in, a, 1, 2, "getsizeof"); return in.mk_int(64); });
    V mods = in.mk_dict();
    for (auto &kv : in.modules) dval(mods).set(in, in.mk_str(kv.first), kv.second);
    b.val("modules", mods);
    return b.m;
}

// ================= os and os.path =================

std::string norm(const std::string &p) {
    if (p.empty()) return ".";
    bool abs_ = p[0] == '/';
    std::vector<std::string> parts;
    size_t a = 0;
    while (a <= p.size()) {
        size_t b = p.find('/', a);
        if (b == std::string::npos) b = p.size();
        std::string s = p.substr(a, b - a);
        if (s.empty() || s == ".") {
        } else if (s == "..") {
            if (!parts.empty() && parts.back() != "..") parts.pop_back();
            else if (!abs_) parts.push_back("..");
        } else
            parts.push_back(s);
        a = b + 1;
    }
    std::string o = abs_ ? "/" : "";
    for (size_t i = 0; i < parts.size(); i++) o += (i ? "/" : "") + parts[i];
    return o.empty() ? "." : o;
}

V os_module(Interp &in) {
    ModBuilder pathm(in, "os.path");
    auto str_arg = [](Interp &in, Args &a, size_t i, const char *name) -> std::string {
        if (i >= a.pos.size()) in.type_error(std::string(name) + "() missing required argument");
        if (a.pos[i]->t != T::Str) in.type_error(std::string(name) + ": path should be string, not " + in.type_name(a.pos[i]));
        return sval(a.pos[i]);
    };
    pathm.fn("join", [](Interp &in, Args &a) {
        if (a.pos.empty()) in.type_error("join() missing 1 required positional argument: 'a'");
        std::string o;
        for (auto &x : a.pos) {
            if (x->t != T::Str) in.type_error("join() argument must be str, not '" + in.type_name(x) + "'");
            const std::string &s = sval(x);
            if (!s.empty() && s[0] == '/') o = s;
            else if (o.empty() || o.back() == '/') o += s;
            else o += "/" + s;
        }
        return in.mk_str(o);
    });
    auto stat_is = [str_arg](int what) {
        return [str_arg, what](Interp &in, Args &a) -> V {
            std::string p = str_arg(in, a, 0, "exists");
            bool dir;
            int64_t size;
            if (in.host.stat(p, dir, size) < 0) return in.False;
            return in.mk_bool(what == 0 || (what == 1 && !dir) || (what == 2 && dir));
        };
    };
    pathm.fn("exists", stat_is(0));
    pathm.fn("isfile", stat_is(1));
    pathm.fn("isdir", stat_is(2));
    pathm.fn("getsize", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "getsize");
        bool dir;
        int64_t size;
        int r = in.host.stat(p, dir, size);
        if (r < 0) in.os_error(r, p);
        return in.mk_int(size);
    });
    pathm.fn("basename", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "basename");
        size_t s = p.rfind('/');
        return in.mk_str(s == std::string::npos ? p : p.substr(s + 1));
    });
    pathm.fn("dirname", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "dirname");
        size_t s = p.rfind('/');
        if (s == std::string::npos) return in.mk_str("");
        std::string d = p.substr(0, s);
        while (d.size() > 1 && d.back() == '/') d.pop_back();
        return in.mk_str(d.empty() ? "/" : d);
    });
    pathm.fn("split", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "split");
        size_t s = p.rfind('/');
        if (s == std::string::npos) return in.mk_tuple({in.mk_str(""), in.mk_str(p)});
        std::string d = p.substr(0, s);
        while (d.size() > 1 && d.back() == '/') d.pop_back();
        return in.mk_tuple({in.mk_str(d.empty() ? "/" : d), in.mk_str(p.substr(s + 1))});
    });
    pathm.fn("splitext", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "splitext");
        size_t s = p.rfind('/'), d = p.rfind('.');
        size_t base = s == std::string::npos ? 0 : s + 1;
        size_t lead = base;
        while (lead < p.size() && p[lead] == '.') lead++;
        if (d == std::string::npos || d < lead) return in.mk_tuple({in.mk_str(p), in.mk_str("")});
        return in.mk_tuple({in.mk_str(p.substr(0, d)), in.mk_str(p.substr(d))});
    });
    pathm.fn("normpath", [str_arg](Interp &in, Args &a) { return in.mk_str(norm(str_arg(in, a, 0, "normpath"))); });
    pathm.fn("abspath", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "abspath");
        return in.mk_str(norm(!p.empty() && p[0] == '/' ? p : in.host.getcwd() + "/" + p));
    });
    pathm.fn("isabs", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "isabs");
        return in.mk_bool(!p.empty() && p[0] == '/');
    });
    pathm.fn("expanduser", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "expanduser");
        if (p.empty() || p[0] != '~' || (p.size() > 1 && p[1] != '/')) return in.mk_str(p);
        return in.mk_str(in.host.getenv("HOME") + p.substr(1));
    });
    pathm.val("sep", in.mk_str("/"));

    ModBuilder b(in, "os");
    b.val("path", pathm.m);
    b.val("sep", in.mk_str("/"));
    b.val("linesep", in.mk_str("\n"));
    b.val("name", in.mk_str("posix"));
    b.val("curdir", in.mk_str("."));
    b.val("pardir", in.mk_str(".."));
    V env = in.mk_dict();
    for (const char *k : {"HOME", "USER", "LOGNAME", "PATH", "PWD", "LANG", "SHELL", "TERM", "HOSTNAME"}) {
        std::string v = in.host.getenv(k);
        if (!v.empty()) dval(env).set(in, in.mk_str(k), in.mk_str(v));
    }
    b.val("environ", env);
    b.fn("getenv", [env](Interp &in, Args &a) {
        if (a.pos.empty() || a.pos[0]->t != T::Str) in.type_error("str expected, not " + (a.pos.empty() ? std::string("nothing") : in.type_name(a.pos[0])));
        V v = dval(env).get(in, a.pos[0]);
        if (v) return v;
        std::string s = in.host.getenv(sval(a.pos[0]));
        if (!s.empty()) return in.mk_str(s);
        return a.pos.size() > 1 ? a.pos[1] : in.None;
    });
    b.fn("getcwd", [](Interp &in, Args &) { return in.mk_str(in.host.getcwd()); });
    b.fn("listdir", [](Interp &in, Args &a) {
        std::string p = a.pos.empty() ? "." : sval(a.pos[0]);
        std::vector<std::string> names;
        int r = in.host.list_dir(p, names);
        if (r < 0) in.os_error(r, p);
        std::vector<V> o;
        for (auto &n : names)
            if (n != "." && n != "..") o.push_back(in.mk_str(n));
        return in.mk_list(o);
    });
    b.fn("mkdir", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "mkdir");
        int r = in.host.mkdir(p);
        if (r < 0) in.os_error(r, p);
        return in.None;
    });
    b.fn("makedirs", [str_arg](Interp &in, Args &a) {
        V ok = a.kwarg("exist_ok");
        std::string p = str_arg(in, a, 0, "makedirs");
        bool exist_ok = ok ? in.truthy(ok) : a.pos.size() > 2 && in.truthy(a.pos[2]);
        std::string cur;
        size_t i = 0;
        bool made = false;
        while (i <= p.size()) {
            size_t j = p.find('/', i);
            if (j == std::string::npos) j = p.size();
            cur = p.substr(0, j);
            i = j + 1;
            if (cur.empty()) continue;
            bool dir;
            int64_t size;
            if (in.host.stat(cur, dir, size) >= 0) {
                if (!dir) in.os_error(EEXIST, cur);
                continue;
            }
            int r = in.host.mkdir(cur);
            if (r < 0) in.os_error(r, cur);
            made = true;
        }
        if (!made && !exist_ok) in.os_error(EEXIST, p);
        return in.None;
    });
    auto rm = [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "remove");
        int r = in.host.remove(p);
        if (r < 0) in.os_error(r, p);
        return in.None;
    };
    b.fn("remove", rm);
    b.fn("unlink", rm);
    b.fn("rmdir", [str_arg](Interp &in, Args &a) {
        std::string p = str_arg(in, a, 0, "rmdir");
        int r = in.host.rmdir(p);
        if (r < 0) in.os_error(r, p);
        return in.None;
    });
    b.fn("rename", [str_arg](Interp &in, Args &a) {
        std::string x = str_arg(in, a, 0, "rename"), y = str_arg(in, a, 1, "rename");
        int r = in.host.rename(x, y);
        if (r < 0) in.os_error(r, x);
        return in.None;
    });
    b.val("replace", b.m->scope->vars["rename"]);
    b.fn("walk", [](Interp &in, Args &a) {
        std::string top = a.pos.empty() ? "." : sval(a.pos[0]);
        std::vector<V> out;
        std::function<void(const std::string &)> go = [&](const std::string &d) {
            std::vector<std::string> names;
            if (in.host.list_dir(d, names) < 0) return;
            std::vector<V> dirs, files;
            std::vector<std::string> subdirs;
            for (auto &n : names) {
                if (n == "." || n == "..") continue;
                bool isdir = false;
                int64_t size;
                std::string full = d == "/" ? "/" + n : d + "/" + n;
                if (in.host.stat(full, isdir, size) >= 0 && isdir) {
                    dirs.push_back(in.mk_str(n));
                    subdirs.push_back(full);
                } else
                    files.push_back(in.mk_str(n));
            }
            out.push_back(in.mk_tuple({in.mk_str(d), in.mk_list(dirs), in.mk_list(files)}));
            for (auto &s : subdirs) go(s);
        };
        go(top);
        size_t i = 0;
        return in.mk_iter([out, i](Interp &, V &v) mutable {
            if (i >= out.size()) return false;
            v = out[i++];
            return true;
        }, "generator");
    });
    b.fn("system", [](Interp &in, Args &) -> V { in.raise("NotImplementedError", "os.system() is not available in the Python of Shield OS"); });
    return b.m;
}

// ================= string =================

V string_module(Interp &in) {
    ModBuilder b(in, "string");
    b.val("ascii_lowercase", in.mk_str("abcdefghijklmnopqrstuvwxyz"));
    b.val("ascii_uppercase", in.mk_str("ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    b.val("ascii_letters", in.mk_str("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    b.val("digits", in.mk_str("0123456789"));
    b.val("hexdigits", in.mk_str("0123456789abcdefABCDEF"));
    b.val("octdigits", in.mk_str("01234567"));
    b.val("punctuation", in.mk_str("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"));
    b.val("whitespace", in.mk_str(" \t\n\r\x0b\x0c"));
    b.val("printable", in.mk_str("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~ \t\n\r\x0b\x0c"));
    b.fn("capwords", [](Interp &in, Args &a) {
        count_args(in, a, 1, 2, "capwords");
        V words = in.call_method(a.pos[0], "split");
        std::vector<V> caps;
        for (auto &w : lval(words)) caps.push_back(in.call_method(w, "capitalize"));
        return in.call_method(in.mk_str(a.pos.size() > 1 ? sval(a.pos[1]) : " "), "join", {in.mk_list(caps)});
    });
    return b.m;
}

// ================= functools =================

V functools_module(Interp &in) {
    ModBuilder b(in, "functools");
    b.fn("reduce", [](Interp &in, Args &a) {
        count_args(in, a, 2, 3, "reduce");
        V it = in.iter(a.pos[1]), acc, x;
        if (a.pos.size() > 2) acc = a.pos[2];
        else if (!in.next(it, acc)) in.type_error("reduce() of empty iterable with no initial value");
        while (in.next(it, x)) acc = in.call(a.pos[0], {acc, x});
        return acc;
    });
    b.fn("partial", [](Interp &in, Args &a) {
        if (a.pos.empty()) in.type_error("partial() missing 1 required positional argument: 'func'");
        V f = a.pos[0];
        std::vector<V> pre(a.pos.begin() + 1, a.pos.end());
        auto kw = a.kw;
        return in.mk_builtin("partial", [f, pre, kw](Interp &in, Args &c) {
            Args all;
            all.pos = pre;
            all.pos.insert(all.pos.end(), c.pos.begin(), c.pos.end());
            all.kw = kw;
            for (auto &k : c.kw) {
                bool replaced = false;
                for (auto &o : all.kw)
                    if (o.first == k.first) o.second = k.second, replaced = true;
                if (!replaced) all.kw.push_back(k);
            }
            return in.call(f, all);
        });
    });
    auto memo = [](Interp &in, V f, int64_t maxsize) -> V {
        V cache = in.mk_dict();
        auto order = std::make_shared<std::vector<V>>();
        V w = in.mk_builtin("cached", [f, cache, maxsize, order](Interp &in, Args &a) {
            std::vector<V> key(a.pos);
            for (auto &k : a.kw) key.push_back(in.mk_tuple({in.mk_str(k.first), k.second}));
            V k = in.mk_tuple(key);
            if (V hit = dval(cache).get(in, k)) return hit;
            V r = in.call(f, a);
            if (maxsize != 0) {
                dval(cache).set(in, k, r);
                order->push_back(k);
                if (maxsize > 0 && (int64_t)order->size() > maxsize) {
                    dval(cache).erase(in, order->front());
                    order->erase(order->begin());
                }
            }
            return r;
        });
        return w;
    };
    b.fn("cache", [memo](Interp &in, Args &a) { count_args(in, a, 1, 1, "cache"); return memo(in, a.pos[0], -1); });
    b.fn("lru_cache", [memo](Interp &in, Args &a) -> V {
        V ms = a.kwarg("maxsize");
        a.kwarg("typed");
        if (!a.pos.empty() && (a.pos[0]->t == T::Func || a.pos[0]->t == T::Builtin || a.pos[0]->t == T::Method)) return memo(in, a.pos[0], 128);
        if (!ms && !a.pos.empty()) ms = a.pos[0];
        int64_t n = !ms || ms->t == T::None ? -1 : in.to_int(ms);
        return in.mk_builtin("lru_cache", [memo, n](Interp &in, Args &c) {
            if (c.pos.size() != 1) in.type_error("lru_cache() expects a function");
            return memo(in, c.pos[0], n);
        });
    });
    b.fn("wraps", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "wraps");
        V wrapped = a.pos[0];
        return in.mk_builtin("wraps", [wrapped](Interp &in, Args &c) {
            if (c.pos.size() != 1) in.type_error("wraps() expects a function");
            V w = c.pos[0];
            if (w->t == T::Func && wrapped->t == T::Func) {
                auto *x = (FuncO *)w.get(), *y = (FuncO *)wrapped.get();
                x->name = y->name;
                x->qualname = y->qualname;
                x->attrs["__wrapped__"] = wrapped;
            }
            return w;
        });
    });
    b.fn("cmp_to_key", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "cmp_to_key");
        V cmp = a.pos[0];
        V cls = in.mk_class("K", {});
        auto *c = (ClassO *)cls.get();
        auto op = [cmp](int which) {
            return [cmp, which](Interp &in, Args &x) -> V {
                V r = in.call(cmp, {((InstO *)x.pos[0].get())->attrs["obj"], ((InstO *)x.pos[1].get())->attrs["obj"]});
                int64_t v = (int64_t)in.to_float(r);
                bool ok = which == 0 ? v < 0 : which == 1 ? v > 0 : which == 2 ? v == 0 : which == 3 ? v <= 0 : v >= 0;
                return in.mk_bool(ok);
            };
        };
        c->dict["__lt__"] = in.mk_builtin("__lt__", op(0));
        c->dict["__gt__"] = in.mk_builtin("__gt__", op(1));
        c->dict["__eq__"] = in.mk_builtin("__eq__", op(2));
        c->dict["__le__"] = in.mk_builtin("__le__", op(3));
        c->dict["__ge__"] = in.mk_builtin("__ge__", op(4));
        return in.mk_builtin("K", [cls](Interp &, Args &x) -> V {
            auto i = std::make_shared<InstO>(cls);
            i->attrs["obj"] = x.pos.at(0);
            return i;
        });
    });
    b.fn("total_ordering", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "total_ordering");
        V cls = a.pos[0];
        if (cls->t != T::Class) in.type_error("total_ordering needs a class");
        auto *c = (ClassO *)cls.get();
        if (!c->lookup("__lt__")) in.raise("ValueError", "must define at least one ordering operation: < (this Python needs __lt__)");
        auto lt = [](Interp &in, const V &x, const V &y) { return in.truthy(in.call_method(x, "__lt__", {y})); };
        if (!c->dict.count("__gt__")) c->dict["__gt__"] = in.mk_builtin("__gt__", [lt](Interp &in, Args &x) { return in.mk_bool(lt(in, x.pos[1], x.pos[0])); });
        if (!c->dict.count("__le__")) c->dict["__le__"] = in.mk_builtin("__le__", [lt](Interp &in, Args &x) { return in.mk_bool(!lt(in, x.pos[1], x.pos[0])); });
        if (!c->dict.count("__ge__")) c->dict["__ge__"] = in.mk_builtin("__ge__", [lt](Interp &in, Args &x) { return in.mk_bool(!lt(in, x.pos[0], x.pos[1])); });
        return cls;
    });
    return b.m;
}

// ================= itertools =================

V vec_iter(Interp &in, std::vector<V> xs, const char *kind) {
    size_t i = 0;
    return in.mk_iter([xs, i](Interp &, V &out) mutable {
        if (i >= xs.size()) return false;
        out = xs[i++];
        return true;
    }, kind);
}

V itertools_module(Interp &in) {
    ModBuilder b(in, "itertools");
    b.fn("count", [](Interp &in, Args &a) {
        V start = arg_or(a, 0, "start", in.mk_int(0)), step = arg_or(a, 1, "step", in.mk_int(1));
        V cur = start;
        return in.mk_iter([cur, step](Interp &in, V &out) mutable {
            out = cur;
            cur = in.binop(O_ADD, cur, step);
            return true;
        }, "count");
    });
    b.fn("cycle", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "cycle");
        auto xs = in.to_vec(a.pos[0]);
        size_t i = 0;
        return in.mk_iter([xs, i](Interp &, V &out) mutable {
            if (xs.empty()) return false;
            out = xs[i++ % xs.size()];
            return true;
        }, "cycle");
    });
    b.fn("repeat", [](Interp &in, Args &a) {
        V times = arg_or(a, 1, "times", nullptr);
        count_args(in, a, 1, 2, "repeat");
        V x = a.pos[0];
        int64_t n = times ? in.to_int(times) : -1;
        return in.mk_iter([x, n](Interp &, V &out) mutable {
            if (n == 0) return false;
            if (n > 0) n--;
            out = x;
            return true;
        }, "repeat");
    });
    b.fn("chain", [](Interp &in, Args &a) {
        std::vector<V> srcs = a.pos;
        size_t k = 0;
        V cur;
        return in.mk_iter([srcs, k, cur](Interp &in, V &out) mutable {
            for (;;) {
                if (!cur) {
                    if (k >= srcs.size()) return false;
                    cur = in.iter(srcs[k++]);
                }
                if (in.next(cur, out)) return true;
                cur = nullptr;
            }
        }, "chain");
    });
    b.fn("islice", [](Interp &in, Args &a) {
        count_args(in, a, 2, 4, "islice");
        V it = in.iter(a.pos[0]);
        int64_t start = 0, stop = -1, step = 1;
        auto get = [&](const V &v, int64_t def) { return v->t == T::None ? def : in.to_int(v); };
        if (a.pos.size() == 2) stop = get(a.pos[1], -1);
        else {
            start = get(a.pos[1], 0);
            stop = get(a.pos[2], -1);
            if (a.pos.size() > 3) step = get(a.pos[3], 1);
        }
        if (start < 0 || step < 1) in.raise("ValueError", "Indices for islice() must be None or an integer: 0 <= x <= sys.maxsize.");
        int64_t pos = 0, next_at = start;
        return in.mk_iter([it, pos, next_at, stop, step](Interp &in, V &out) mutable {
            if (stop >= 0 && next_at >= stop) return false;
            V x;
            while (pos <= next_at) {
                if (!in.next(it, x)) return false;
                pos++;
            }
            out = x;
            next_at += step;
            return true;
        }, "islice");
    });
    b.fn("product", [](Interp &in, Args &a) {
        V rep = a.kwarg("repeat");
        int64_t r = rep ? in.to_int(rep) : 1;
        std::vector<std::vector<V>> pools;
        for (int64_t k = 0; k < r; k++)
            for (auto &p : a.pos) pools.push_back(in.to_vec(p));
        std::vector<V> out;
        std::vector<size_t> idx(pools.size(), 0);
        bool any_empty = false;
        for (auto &p : pools) any_empty |= p.empty();
        if (!any_empty) {
            for (;;) {
                std::vector<V> t;
                for (size_t i = 0; i < pools.size(); i++) t.push_back(pools[i][idx[i]]);
                out.push_back(in.mk_tuple(t));
                if ((out.size() & 4095) == 0 && in.host.interrupted()) in.raise("KeyboardInterrupt", "");
                if (out.size() > 10000000) in.raise("MemoryError", "");
                int i = (int)pools.size() - 1;
                while (i >= 0 && ++idx[i] == pools[i].size()) idx[i--] = 0;
                if (i < 0) break;
            }
        }
        return vec_iter(in, out, "product");
    });
    auto choose = [](int kind) {
        // 0 permutations, 1 combinations, 2 combinations with replacement
        return [kind](Interp &in, Args &a) -> V {
            V rv = arg_or(a, 1, "r", nullptr);
            auto pool = in.to_vec(a.pos.at(0));
            int64_t n = (int64_t)pool.size(), r = rv && rv->t != T::None ? in.to_int(rv) : (kind == 0 ? n : -1);
            if (r < 0) in.type_error("missing argument r");
            std::vector<V> out;
            std::vector<int64_t> cur;
            std::vector<bool> used(n, false);
            std::function<void(int64_t)> go = [&](int64_t from) {
                if ((int64_t)cur.size() == r) {
                    std::vector<V> t;
                    for (auto i : cur) t.push_back(pool[i]);
                    out.push_back(in.mk_tuple(t));
                    if (out.size() > 10000000) in.raise("MemoryError", "");
                    return;
                }
                for (int64_t i = kind == 0 ? 0 : from; i < n; i++) {
                    if (kind == 0 && used[i]) continue;
                    used[i] = true;
                    cur.push_back(i);
                    go(kind == 1 ? i + 1 : i);
                    cur.pop_back();
                    used[i] = false;
                }
            };
            if (r <= n || kind == 2) go(0);
            return vec_iter(in, out, kind == 0 ? "permutations" : "combinations");
        };
    };
    b.fn("permutations", choose(0));
    b.fn("combinations", choose(1));
    b.fn("combinations_with_replacement", choose(2));
    b.fn("accumulate", [](Interp &in, Args &a) {
        V f = arg_or(a, 1, "func", in.None), init = a.kwarg("initial");
        V it = in.iter(a.pos.at(0));
        V acc = init;
        bool first = true;
        return in.mk_iter([it, f, acc, first](Interp &in, V &out) mutable {
            if (first && acc) {
                first = false;
                out = acc;
                return true;
            }
            first = false;
            V x;
            if (!in.next(it, x)) return false;
            acc = !acc ? x : f->t == T::None ? in.binop(O_ADD, acc, x) : in.call(f, {acc, x});
            out = acc;
            return true;
        }, "accumulate");
    });
    b.fn("zip_longest", [](Interp &in, Args &a) {
        V fill = a.kwarg("fillvalue");
        if (!fill) fill = in.None;
        std::vector<V> its;
        for (auto &p : a.pos) its.push_back(in.iter(p));
        std::vector<bool> done(its.size(), false);
        return in.mk_iter([its, done, fill](Interp &in, V &out) mutable {
            std::vector<V> t;
            bool any = false;
            for (size_t k = 0; k < its.size(); k++) {
                V x;
                if (!done[k] && in.next(its[k], x)) any = true;
                else done[k] = true, x = fill;
                t.push_back(x);
            }
            if (!any) return false;
            out = in.mk_tuple(t);
            return true;
        }, "zip_longest");
    });
    b.fn("starmap", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "starmap");
        V f = a.pos[0], it = in.iter(a.pos[1]);
        return in.mk_iter([f, it](Interp &in, V &out) {
            V x;
            if (!in.next(it, x)) return false;
            out = in.call(f, in.to_vec(x));
            return true;
        }, "starmap");
    });
    b.fn("takewhile", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "takewhile");
        V f = a.pos[0], it = in.iter(a.pos[1]);
        bool stop = false;
        return in.mk_iter([f, it, stop](Interp &in, V &out) mutable {
            if (stop || !in.next(it, out)) return false;
            if (!in.truthy(in.call(f, {out}))) return stop = true, false;
            return true;
        }, "takewhile");
    });
    b.fn("dropwhile", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "dropwhile");
        V f = a.pos[0], it = in.iter(a.pos[1]);
        bool dropping = true;
        return in.mk_iter([f, it, dropping](Interp &in, V &out) mutable {
            while (in.next(it, out)) {
                if (dropping && in.truthy(in.call(f, {out}))) continue;
                dropping = false;
                return true;
            }
            return false;
        }, "dropwhile");
    });
    b.fn("compress", [](Interp &in, Args &a) {
        count_args(in, a, 2, 2, "compress");
        V d = in.iter(a.pos[0]), s = in.iter(a.pos[1]);
        return in.mk_iter([d, s](Interp &in, V &out) {
            V x, y;
            while (in.next(d, x) && in.next(s, y))
                if (in.truthy(y)) {
                    out = x;
                    return true;
                }
            return false;
        }, "compress");
    });
    b.fn("pairwise", [](Interp &in, Args &a) {
        count_args(in, a, 1, 1, "pairwise");
        V it = in.iter(a.pos[0]), prev;
        return in.mk_iter([it, prev](Interp &in, V &out) mutable {
            if (!prev && !in.next(it, prev)) return false;
            V x;
            if (!in.next(it, x)) return false;
            out = in.mk_tuple({prev, x});
            prev = x;
            return true;
        }, "pairwise");
    });
    b.fn("groupby", [](Interp &in, Args &a) {
        V key = arg_or(a, 1, "key", in.None);
        auto xs = in.to_vec(a.pos.at(0));
        std::vector<V> groups;
        size_t i = 0;
        while (i < xs.size()) {
            V k = key->t == T::None ? xs[i] : in.call(key, {xs[i]});
            std::vector<V> g;
            while (i < xs.size()) {
                V k2 = key->t == T::None ? xs[i] : in.call(key, {xs[i]});
                if (!in.eq(k, k2)) break;
                g.push_back(xs[i++]);
            }
            groups.push_back(in.mk_tuple({k, vec_iter(in, g, "_grouper")}));
        }
        return vec_iter(in, groups, "groupby");
    });
    return b.m;
}

}  // namespace

// ================= json =================

namespace {

void json_str(std::string &o, const std::string &s, bool ascii) {
    o += '"';
    size_t i = 0;
    uint32_t c;
    while (i < s.size()) {
        size_t start = i;
        utf8_next(s, i, c);
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            case '\b': o += "\\b"; break;
            case '\f': o += "\\f"; break;
            default:
                if (c < 0x20 || (ascii && c >= 0x7F)) {
                    char b[16];
                    if (c >= 0x10000) {
                        uint32_t v = c - 0x10000;
                        snprintf(b, sizeof b, "\\u%04x\\u%04x", 0xD800 + (v >> 10), 0xDC00 + (v & 0x3FF));
                    } else
                        snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else
                    o += s.substr(start, i - start);
        }
    }
    o += '"';
}

struct JsonOut {
    Interp &in;
    std::string indent;  // empty: all on one line
    bool pretty = false, sort = false, ascii = true;
    std::string item_sep = ", ", key_sep = ": ";
    V def;
    int depth = 0;

    void put(std::string &o, const V &v, int level) {
        if (++depth > 500) in.raise("RecursionError", "maximum recursion depth exceeded while encoding a JSON object");
        struct D {
            int &d;
            ~D() { d--; }
        } dd{depth};
        switch (v->t) {
            case T::None: o += "null"; return;
            case T::Bool: o += ((BoolO *)v.get())->v ? "true" : "false"; return;
            case T::Int: o += int_str(ival(v)); return;
            case T::Float: {
                double d = fval(v);
                o += std::isnan(d) ? "NaN" : std::isinf(d) ? (d > 0 ? "Infinity" : "-Infinity") : float_repr(d);
                return;
            }
            case T::Str: json_str(o, sval(v), ascii); return;
            case T::List: case T::Tuple: {
                auto &xs = v->t == T::List ? lval(v) : tval(v);
                if (xs.empty()) {
                    o += "[]";
                    return;
                }
                o += "[";
                for (size_t i = 0; i < xs.size(); i++) {
                    if (i) o += pretty ? "," : item_sep;
                    newline(o, level + 1);
                    put(o, xs[i], level + 1);
                }
                newline(o, level);
                o += "]";
                return;
            }
            case T::Dict: {
                auto es = dval(v).entries();
                if (es.empty()) {
                    o += "{}";
                    return;
                }
                std::vector<std::pair<std::string, V>> items;
                for (auto &e : es) {
                    std::string k;
                    switch (e.first->t) {
                        case T::Str: k = sval(e.first); break;
                        case T::Int: k = int_str(ival(e.first)); break;
                        case T::Float: k = float_repr(fval(e.first)); break;
                        case T::Bool: k = ((BoolO *)e.first.get())->v ? "true" : "false"; break;
                        case T::None: k = "null"; break;
                        default: in.type_error("keys must be str, int, float, bool or None, not " + in.type_name(e.first));
                    }
                    items.push_back({k, e.second});
                }
                if (sort) std::stable_sort(items.begin(), items.end(), [](auto &x, auto &y) { return x.first < y.first; });
                o += "{";
                for (size_t i = 0; i < items.size(); i++) {
                    if (i) o += pretty ? "," : item_sep;
                    newline(o, level + 1);
                    json_str(o, items[i].first, ascii);
                    o += key_sep;
                    put(o, items[i].second, level + 1);
                }
                newline(o, level);
                o += "}";
                return;
            }
            default:
                if (def && def->t != T::None) {
                    put(o, in.call(def, {v}), level);
                    return;
                }
                in.type_error("Object of type " + in.type_name(v) + " is not JSON serializable");
        }
    }
    void newline(std::string &o, int level) {
        if (!pretty) return;
        o += "\n";
        for (int i = 0; i < level; i++) o += indent;
    }
};

struct JsonIn {
    Interp &in;
    const std::string &s;
    size_t i = 0;
    int depth = 0;

    [[noreturn]] void fail(const std::string &msg, size_t at) {
        int line = 1, col = 1;
        for (size_t k = 0; k < at && k < s.size(); k++) {
            if (s[k] == '\n') line++, col = 1;
            else col++;
        }
        V e = in.mk_exc(in.exc["json.JSONDecodeError"] ? in.exc["json.JSONDecodeError"] : in.exc["ValueError"],
                        {in.mk_str(msg + ": line " + std::to_string(line) + " column " + std::to_string(col) + " (char " + std::to_string(at) + ")")});
        throw PyErr{e};
    }
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
    }
    V value() {
        ws();
        if (i >= s.size()) fail("Expecting value", i);
        if (++depth > 1000) in.raise("RecursionError", "maximum recursion depth exceeded while decoding a JSON document");
        struct D {
            int &d;
            ~D() { d--; }
        } dd{depth};
        char c = s[i];
        if (c == '{') {
            i++;
            V d = in.mk_dict();
            ws();
            if (i < s.size() && s[i] == '}') {
                i++;
                return d;
            }
            for (;;) {
                ws();
                if (i >= s.size() || s[i] != '"') fail("Expecting property name enclosed in double quotes", i);
                V k = string();
                ws();
                if (i >= s.size() || s[i] != ':') fail("Expecting ':' delimiter", i);
                i++;
                V v = value();
                dval(d).set(in, k, v);
                ws();
                if (i < s.size() && s[i] == ',') {
                    i++;
                    continue;
                }
                if (i < s.size() && s[i] == '}') {
                    i++;
                    return d;
                }
                fail("Expecting ',' delimiter", i);
            }
        }
        if (c == '[') {
            i++;
            std::vector<V> xs;
            ws();
            if (i < s.size() && s[i] == ']') {
                i++;
                return in.mk_list(xs);
            }
            for (;;) {
                xs.push_back(value());
                ws();
                if (i < s.size() && s[i] == ',') {
                    i++;
                    continue;
                }
                if (i < s.size() && s[i] == ']') {
                    i++;
                    return in.mk_list(xs);
                }
                fail("Expecting ',' delimiter", i);
            }
        }
        if (c == '"') return string();
        auto word = [&](const char *w) { return s.compare(i, strlen(w), w) == 0; };
        if (word("true")) return i += 4, in.True;
        if (word("false")) return i += 5, in.False;
        if (word("null")) return i += 4, in.None;
        if (word("NaN")) return i += 3, in.mk_float(NAN);
        if (word("Infinity")) return i += 8, in.mk_float(INFINITY);
        if (word("-Infinity")) return i += 9, in.mk_float(-INFINITY);
        if (c == '-' || isdigit((unsigned char)c)) {
            size_t a = i;
            if (s[i] == '-') i++;
            if (i >= s.size() || !isdigit((unsigned char)s[i])) fail("Expecting value", a);
            if (s[i] == '0') i++;
            else
                while (i < s.size() && isdigit((unsigned char)s[i])) i++;
            bool flt = false;
            if (i < s.size() && s[i] == '.' && i + 1 < s.size() && isdigit((unsigned char)s[i + 1])) {
                flt = true;
                i++;
                while (i < s.size() && isdigit((unsigned char)s[i])) i++;
            }
            if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
                size_t save = i;
                i++;
                if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
                if (i < s.size() && isdigit((unsigned char)s[i])) {
                    flt = true;
                    while (i < s.size() && isdigit((unsigned char)s[i])) i++;
                } else
                    i = save;
            }
            std::string num = s.substr(a, i - a);
            if (flt) return in.mk_float(strtod(num.c_str(), nullptr));
            int64_t v;
            bool over;
            bool neg = num[0] == '-';
            if (!parse_int(neg ? num.substr(1) : num, 10, v, over)) return in.mk_float(strtod(num.c_str(), nullptr));
            return in.mk_int(neg ? -v : v);
        }
        fail("Expecting value", i);
    }
    V string() {
        size_t start = i;
        i++;
        std::string o;
        for (;;) {
            if (i >= s.size()) fail("Unterminated string starting at", start);
            char c = s[i++];
            if (c == '"') break;
            if (c == '\\') {
                if (i >= s.size()) fail("Unterminated string starting at", start);
                char e = s[i++];
                switch (e) {
                    case '"': o += '"'; break;
                    case '\\': o += '\\'; break;
                    case '/': o += '/'; break;
                    case 'b': o += '\b'; break;
                    case 'f': o += '\f'; break;
                    case 'n': o += '\n'; break;
                    case 'r': o += '\r'; break;
                    case 't': o += '\t'; break;
                    case 'u': {
                        auto hex4 = [&](size_t at) -> int64_t {
                            if (at + 4 > s.size()) return -1;
                            int64_t v = 0;
                            for (size_t k = at; k < at + 4; k++) {
                                char h = s[k];
                                int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                                if (d < 0) return -1;
                                v = v * 16 + d;
                            }
                            return v;
                        };
                        int64_t cp = hex4(i);
                        if (cp < 0) fail("Invalid \\uXXXX escape", i - 1);
                        i += 4;
                        if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                            int64_t lo = hex4(i + 2);
                            if (lo >= 0xDC00 && lo < 0xE000) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                i += 6;
                            }
                        }
                        o += utf8_encode((uint32_t)cp);
                        break;
                    }
                    default: fail("Invalid \\escape", i - 2);
                }
                continue;
            }
            if ((unsigned char)c < 0x20) fail("Invalid control character at", i - 1);
            o += c;
        }
        return in.mk_str(o);
    }
};

}  // namespace

V json_module(Interp &in) {
    ModBuilder b(in, "json");
    if (!in.exc.count("json.JSONDecodeError")) {
        V e = in.mk_class("JSONDecodeError", {in.exc["ValueError"]});
        ((ClassO *)e.get())->dict["__module__"] = in.mk_str("json.decoder");
        in.exc["json.JSONDecodeError"] = e;
    }
    b.val("JSONDecodeError", in.exc["json.JSONDecodeError"]);
    auto dumps = [](Interp &in, Args &a) -> V {
        JsonOut j{in};
        V ind = a.kwarg("indent"), sk = a.kwarg("sort_keys"), ea = a.kwarg("ensure_ascii"), sep = a.kwarg("separators");
        j.def = a.kwarg("default");
        a.kwarg("cls");
        a.kwarg("allow_nan");
        a.kwarg("skipkeys");
        a.kwarg("check_circular");
        if (!a.kw.empty()) in.type_error("dumps() got an unexpected keyword argument '" + a.kw[0].first + "'");
        if (a.pos.size() != 1) in.type_error("dumps() takes 1 positional argument");
        if (ind && ind->t != T::None) {
            j.pretty = true;
            j.indent = ind->t == T::Str ? sval(ind) : std::string((size_t)std::max<int64_t>(0, in.to_int(ind)), ' ');
            j.item_sep = ",";
        }
        if (sk) j.sort = in.truthy(sk);
        if (ea) j.ascii = in.truthy(ea);
        if (sep && sep->t != T::None) {
            auto parts = in.to_vec(sep);
            if (parts.size() != 2) in.raise("ValueError", "separators must be a pair");
            j.item_sep = sval(parts[0]);
            j.key_sep = sval(parts[1]);
        }
        std::string o;
        j.put(o, a.pos[0], 0);
        return in.mk_str(o);
    };
    auto loads = [](Interp &in, Args &a) -> V {
        if (a.pos.size() != 1) in.type_error("loads() takes 1 positional argument");
        if (a.pos[0]->t != T::Str) in.type_error("the JSON object must be str, not " + in.type_name(a.pos[0]));
        JsonIn j{in, sval(a.pos[0])};
        V v = j.value();
        j.ws();
        if (j.i < j.s.size()) j.fail("Extra data", j.i);
        return v;
    };
    b.fn("dumps", dumps);
    b.fn("loads", loads);
    b.fn("dump", [dumps](Interp &in, Args &a) {
        if (a.pos.size() != 2) in.type_error("dump() takes 2 positional arguments");
        V fp = a.pos[1];
        a.pos.pop_back();
        V s = dumps(in, a);
        in.call_method(fp, "write", {s});
        return in.None;
    });
    b.fn("load", [loads](Interp &in, Args &a) {
        if (a.pos.size() != 1) in.type_error("load() takes 1 positional argument");
        Args b2({in.call_method(a.pos[0], "read")});
        return loads(in, b2);
    });
    return b.m;
}

V Interp::builtin_module(const std::string &name) {
    if (name == "builtins") {
        auto m = std::make_shared<ModuleO>("builtins");
        for (auto &kv : builtins) m->scope->vars[kv.first] = kv.second;
        return m;
    }
    if (name == "math") return math_module(*this);
    if (name == "random") return random_module(*this);
    if (name == "time") return time_module(*this);
    if (name == "sys") return sys_module(*this);
    if (name == "os") return os_module(*this);
    if (name == "json") return json_module(*this);
    if (name == "string") return string_module(*this);
    if (name == "functools") return functools_module(*this);
    if (name == "itertools") return itertools_module(*this);
    return nullptr;
}

}  // namespace py
