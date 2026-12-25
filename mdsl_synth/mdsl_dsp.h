#pragma once
#include "mdsl_types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace mdsl_dsp {

    constexpr double kPi = 3.14159265358979323846;

    struct BiquadStereo {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1_l = 0.0, z2_l = 0.0, z1_r = 0.0, z2_r = 0.0;
        bool active = false;

        void configure_low_shelf(double freq, double gain_db, double fs) {
            if (std::abs(gain_db) < 1e-4) { active = false; return; }
            active = true;
            double A = std::pow(10.0, gain_db / 40.0);
            double w0 = 2.0 * kPi * freq / fs;
            double cos_w = std::cos(w0);
            double sin_w = std::sin(w0);
            double alpha = sin_w / 2.0 * std::sqrt(2.0);
            double sqA2 = 2.0 * std::sqrt(A) * alpha;

            double a0 = (A + 1.0) + (A - 1.0) * cos_w + sqA2;
            b0 = (A * ((A + 1.0) - (A - 1.0) * cos_w + sqA2)) / a0;
            b1 = (2.0 * A * ((A - 1.0) - (A + 1.0) * cos_w)) / a0;
            b2 = (A * ((A + 1.0) - (A - 1.0) * cos_w - sqA2)) / a0;
            a1 = (-2.0 * ((A - 1.0) + (A + 1.0) * cos_w)) / a0;
            a2 = ((A + 1.0) + (A - 1.0) * cos_w - sqA2) / a0;
        }

        void configure_high_shelf(double freq, double gain_db, double fs) {
            if (std::abs(gain_db) < 1e-4) { active = false; return; }
            active = true;
            double A = std::pow(10.0, gain_db / 40.0);
            double w0 = 2.0 * kPi * freq / fs;
            double cos_w = std::cos(w0);
            double sin_w = std::sin(w0);
            double alpha = sin_w / 2.0 * std::sqrt(2.0);
            double sqA2 = 2.0 * std::sqrt(A) * alpha;

            double a0 = (A + 1.0) - (A - 1.0) * cos_w + sqA2;
            b0 = (A * ((A + 1.0) + (A - 1.0) * cos_w + sqA2)) / a0;
            b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cos_w)) / a0;
            b2 = (A * ((A + 1.0) + (A - 1.0) * cos_w - sqA2)) / a0;
            a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cos_w)) / a0;
            a2 = ((A + 1.0) - (A - 1.0) * cos_w - sqA2) / a0;
        }

        void process(float* left, float* right, size_t n) {
            if (!active) return;
            for (size_t i = 0; i < n; ++i) {
                double xl = left[i];
                double yl = b0 * xl + z1_l;
                z1_l = b1 * xl - a1 * yl + z2_l;
                z2_l = b2 * xl - a2 * yl;
                left[i] = static_cast<float>(yl);

                double xr = right[i];
                double yr = b0 * xr + z1_r;
                z1_r = b1 * xr - a1 * yr + z2_r;
                z2_r = b2 * xr - a2 * yr;
                right[i] = static_cast<float>(yr);
            }
        }
    };

    struct CompressorStereo {
        bool active = false;
        float thresh_db = -10.0f;
        float ratio = 1.0f;
        float env = 0.0f;
        float attack_coeff = 0.0f;
        float release_coeff = 0.0f;

        void configure(float strength, double fs) {
            if (strength <= 1e-4f) { active = false; return; }
            active = true;
            thresh_db = -10.0f - strength * 15.0f;
            ratio = 1.0f + strength * 5.0f;
            attack_coeff = std::exp(-1.0f / static_cast<float>(0.010 * fs));
            release_coeff = std::exp(-1.0f / static_cast<float>(0.100 * fs));
        }

        void process(float* left, float* right, size_t n) {
            if (!active) return;
            for (size_t i = 0; i < n; ++i) {
                float peak = std::max(std::abs(left[i]), std::abs(right[i]));
                float coeff = (peak > env) ? attack_coeff : release_coeff;
                env = coeff * env + (1.0f - coeff) * peak;

                float env_db = (env > 1e-6f) ? 20.0f * std::log10(env) : -120.0f;
                float gain = 1.0f;
                if (env_db > thresh_db) {
                    float over_db = env_db - thresh_db;
                    float reduced_db = over_db * (1.0f - 1.0f / ratio);
                    gain = std::pow(10.0f, -reduced_db / 20.0f);
                }
                left[i] *= gain;
                right[i] *= gain;
            }
        }
    };
    struct FreeverbStereo {
        bool active = false;
        float wet = 0.0f;
        float dry = 1.0f;

        struct Comb {
            std::vector<float> buf;
            size_t idx = 0;
            float filter_store = 0.0f;
            float feedback = 0.84f;
            float damp1 = 0.2f;
            float damp2 = 0.8f;

            void init(size_t sz) { buf.assign(sz, 0.0f); idx = 0; filter_store = 0.0f; }
            float process(float in) {
                float out = buf[idx];
                filter_store = (out * damp2) + (filter_store * damp1);
                buf[idx] = in + (filter_store * feedback);
                if (++idx >= buf.size()) idx = 0;
                return out;
            }
        };

        struct Allpass {
            std::vector<float> buf;
            size_t idx = 0;
            void init(size_t sz) { buf.assign(sz, 0.0f); idx = 0; }
            float process(float in) {
                float bufout = buf[idx];
                float out = -in + bufout;
                buf[idx] = in + (bufout * 0.5f);
                if (++idx >= buf.size()) idx = 0;
                return out;
            }
        };

        std::array<Comb, 8> comb_l, comb_r;
        std::array<Allpass, 4> ap_l, ap_r;

        void configure(float wet_level, double fs) {
            if (wet_level <= 1e-4f) { active = false; return; }
            active = true;
            wet = wet_level * 0.35f;
            dry = 1.0f - wet_level * 0.5f;

            const double scale = fs / 44100.0;
            const int comb_tunings[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
            const int ap_tunings[4] = { 556, 441, 341, 225 };
            for (int i = 0; i < 8; ++i) {
                comb_l[i].init(static_cast<size_t>(comb_tunings[i] * scale));
                comb_r[i].init(static_cast<size_t>((comb_tunings[i] + 23) * scale));
            }
            for (int i = 0; i < 4; ++i) {
                ap_l[i].init(static_cast<size_t>(ap_tunings[i] * scale));
                ap_r[i].init(static_cast<size_t>((ap_tunings[i] + 23) * scale));
            }
        }

        void process(float* left, float* right, size_t n) {
            if (!active) return;
            for (size_t i = 0; i < n; ++i) {
                float in_mono = (left[i] + right[i]) * 0.015f;
                float out_l = 0.0f, out_r = 0.0f;
                for (int c = 0; c < 8; ++c) {
                    out_l += comb_l[c].process(in_mono);
                    out_r += comb_r[c].process(in_mono);
                }
                for (int a = 0; a < 4; ++a) {
                    out_l = ap_l[a].process(out_l);
                    out_r = ap_r[a].process(out_r);
                }
                left[i] = left[i] * dry + out_l * wet;
                right[i] = right[i] * dry + out_r * wet;
            }
        }
    };

    struct BusProcessor {
        BiquadStereo low_shelf;
        BiquadStereo high_shelf;
        CompressorStereo comp;
        FreeverbStereo reverb;
        float norm_db = NAN;
        bool limiter = false;
        float lim_gain = 1.0f;

        void configure(const MdslBusDef& cfg, double fs) {
            low_shelf.configure_low_shelf(150.0, cfg.bass_db, fs);
            high_shelf.configure_high_shelf(4000.0, cfg.treble_db, fs);
            comp.configure(cfg.comp_amount, fs);
            reverb.configure(cfg.reverb_wet, fs);
            norm_db = cfg.norm_db;
            limiter = (cfg.limiter != 0);
            lim_gain = 1.0f;
        }

        void process_block(float* left, float* right, size_t n) {
            low_shelf.process(left, right, n);
            high_shelf.process(left, right, n);
            comp.process(left, right, n);
            reverb.process(left, right, n);

            if (limiter) {
                const float ceil_lin = std::pow(10.0f, -0.5f / 20.0f);
                const float rel = std::exp(-1.0f / static_cast<float>(0.050 * MDSL_SAMPLE_RATE));
                for (size_t i = 0; i < n; ++i) {
                    float peak = std::max(std::abs(left[i]), std::abs(right[i]));
                    float target = (peak > ceil_lin) ? (ceil_lin / peak) : 1.0f;
                    if (target < lim_gain) lim_gain = target;
                    else lim_gain = rel * lim_gain + (1.0f - rel) * target;
                    left[i] *= lim_gain;
                    right[i] *= lim_gain;
                }
            }
        }

        void apply_offline_norm(float* left, float* right, size_t n) const {
            if (std::isnan(norm_db)) return;
            float peak = 0.0f;
            for (size_t i = 0; i < n; ++i) {
                peak = std::max(peak, std::max(std::abs(left[i]), std::abs(right[i])));
            }
            if (peak > 1e-7f) {
                float target_lin = std::pow(10.0f, norm_db / 20.0f);
                float scale = target_lin / peak;
                for (size_t i = 0; i < n; ++i) {
                    left[i] *= scale;
                    right[i] *= scale;
                }
            }
        }
    };

} // namespace mdsl_dsp
