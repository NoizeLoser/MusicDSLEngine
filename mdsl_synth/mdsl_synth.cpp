#include "mdsl_synth.h"
#include "mdsl_dsp.h"

#include <fluidsynth.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

struct MdslSynthEngine {
    std::vector<uint8_t> sf2_memory; // ‘айл .sf2 хранитс€ в RAM целиком Ч читаетс€ с диска 1 раз!
    std::string last_error;

    MdslVstRenderFn vst_fn = nullptr;
    void* vst_user_data = nullptr;
};

struct SfInfo {
    int64_t frames;
    int samplerate;
    int channels;
    int format;
    int sections;
    int seekable;
};

struct SndfileApi {
    using OpenFn = void* (*)(const char* path, int mode, SfInfo* sfinfo);
    using SeekFn = int64_t(*)(void* sndfile, int64_t frames, int whence);
    using ReadFloatFn = int64_t(*)(void* sndfile, float* ptr, int64_t frames);
    using CloseFn = int (*)(void* sndfile);

    OpenFn sf_open = nullptr;
    SeekFn sf_seek = nullptr;
    ReadFloatFn sf_readf_float = nullptr;
    CloseFn sf_close = nullptr;
    bool loaded = false;

    SndfileApi() {
#if defined(_WIN32)
        HMODULE mod = LoadLibraryA("sndfile.dll");
        if (!mod) mod = LoadLibraryA("libsndfile-1.dll");
        if (mod) {
            sf_open = reinterpret_cast<OpenFn>(GetProcAddress(mod, "sf_open"));
            sf_seek = reinterpret_cast<SeekFn>(GetProcAddress(mod, "sf_seek"));
            sf_readf_float = reinterpret_cast<ReadFloatFn>(GetProcAddress(mod, "sf_readf_float"));
            sf_close = reinterpret_cast<CloseFn>(GetProcAddress(mod, "sf_close"));
        }
#else
        void* mod = dlopen("libsndfile.so.1", RTLD_LAZY);
        if (!mod) mod = dlopen("libsndfile.so", RTLD_LAZY);
        if (mod) {
            sf_open = reinterpret_cast<OpenFn>(dlsym(mod, "sf_open"));
            sf_seek = reinterpret_cast<SeekFn>(dlsym(mod, "sf_seek"));
            sf_readf_float = reinterpret_cast<ReadFloatFn>(dlsym(mod, "sf_readf_float"));
            sf_close = reinterpret_cast<CloseFn>(dlsym(mod, "sf_close"));
        }
#endif
        loaded = (sf_open && sf_seek && sf_readf_float && sf_close);
    }
};

static SndfileApi& get_sndfile() {
    static SndfileApi api;
    return api;
}
static void extract_audio_slice_44k(
    const char* file_path,
    double offset_sec,
    double dur_sec,
    std::vector<float>& out_l,
    std::vector<float>& out_r
) {
    size_t target_frames = static_cast<size_t>(std::max(0.0, dur_sec) * MDSL_SAMPLE_RATE);
    out_l.assign(target_frames, 0.0f);
    out_r.assign(target_frames, 0.0f);
    if (target_frames == 0 || !file_path) return;

    auto& sf = get_sndfile();
    if (!sf.loaded) return;

    SfInfo info{};
    void* handle = sf.sf_open(file_path, 0x10, &info);
    if (!handle || info.samplerate <= 0 || info.channels <= 0) {
        if (handle) sf.sf_close(handle);
        return;
    }

    double ratio = static_cast<double>(info.samplerate) / MDSL_SAMPLE_RATE;
    int64_t start_src = static_cast<int64_t>(offset_sec * info.samplerate);
    if (start_src < info.frames) {
        sf.sf_seek(handle, start_src, 0);
        int64_t need_src = static_cast<int64_t>(std::ceil(target_frames * ratio)) + 4;
        std::vector<float> raw(static_cast<size_t>(need_src * info.channels), 0.0f);
        int64_t got = sf.sf_readf_float(handle, raw.data(), need_src);

        if (got > 0) {
            for (size_t i = 0; i < target_frames; ++i) {
                double src_pos = i * ratio;
                int64_t i0 = static_cast<int64_t>(src_pos);
                if (i0 >= got) break;
                int64_t i1 = std::min<int64_t>(i0 + 1, got - 1);
                float frac = static_cast<float>(src_pos - i0);

                float l0 = raw[i0 * info.channels];
                float l1 = raw[i1 * info.channels];
                out_l[i] = l0 + frac * (l1 - l0);

                if (info.channels >= 2) {
                    float r0 = raw[i0 * info.channels + 1];
                    float r1 = raw[i1 * info.channels + 1];
                    out_r[i] = r0 + frac * (r1 - r0);
                }
                else {
                    out_r[i] = out_l[i];
                }
            }
        }
    }
    sf.sf_close(handle);

    size_t fade = std::min<size_t>(static_cast<size_t>(0.015 * MDSL_SAMPLE_RATE), target_frames / 2);
    if (fade > 0) {
        for (size_t i = 0; i < fade; ++i) {
            float g_in = static_cast<float>(i) / static_cast<float>(fade);
            float g_out = 1.0f - g_in;
            out_l[i] *= g_in;
            out_r[i] *= g_in;
            out_l[target_frames - fade + i] *= g_out;
            out_r[target_frames - fade + i] *= g_out;
        }
    }
}

struct MemSf2File {
    const uint8_t* data;
    size_t size;
    size_t pos;
};

static void* mem_sf2_open(const char* filename) {
    uintptr_t ptr_val = std::stoull(filename);
    auto* f = reinterpret_cast<MemSf2File*>(ptr_val);
    f->pos = 0;
    return f;
}

static int mem_sf2_read(void* buf, fluid_long_long_t count, void* handle) {
    auto* f = static_cast<MemSf2File*>(handle);
    if (count < 0 || f->pos + static_cast<size_t>(count) > f->size) return FLUID_FAILED;
    std::memcpy(buf, f->data + f->pos, static_cast<size_t>(count));
    f->pos += static_cast<size_t>(count);
    return FLUID_OK;
}

static int mem_sf2_seek(void* handle, fluid_long_long_t offset, int origin) {
    auto* f = static_cast<MemSf2File*>(handle);
    size_t new_pos = 0;
    if (origin == SEEK_SET) new_pos = static_cast<size_t>(offset);
    else if (origin == SEEK_CUR) new_pos = f->pos + static_cast<size_t>(offset);
    else if (origin == SEEK_END) new_pos = f->size + static_cast<size_t>(offset);
    if (new_pos > f->size) return FLUID_FAILED;
    f->pos = new_pos;
    return FLUID_OK;
}

static int mem_sf2_close(void* handle) {
    delete static_cast<MemSf2File*>(handle);
    return FLUID_OK;
}

static fluid_long_long_t mem_sf2_tell(void* handle) {
    return static_cast<fluid_long_long_t>(static_cast<MemSf2File*>(handle)->pos);
}

static int load_sf2_into_synth(fluid_synth_t* synth, MdslSynthEngine* engine) {
    if (engine->sf2_memory.empty()) return FLUID_FAILED;
    fluid_sfloader_t* loader = new_fluid_defsfloader(fluid_synth_get_settings(synth));
    fluid_sfloader_set_callbacks(loader, mem_sf2_open, mem_sf2_read, mem_sf2_seek, mem_sf2_tell, mem_sf2_close);
    fluid_synth_add_sfloader(synth, loader);

    auto* mem_handle = new MemSf2File{ engine->sf2_memory.data(), engine->sf2_memory.size(), 0 };
    std::string addr_str = std::to_string(reinterpret_cast<uintptr_t>(mem_handle));
    return fluid_synth_sfload(synth, addr_str.c_str(), 1);
}
struct ScheduledMidiEvent {
    size_t sample_pos;
    int32_t note;
    int32_t velocity;
};

struct PreRenderedSlice {
    size_t start_sample;
    std::vector<float> left;
    std::vector<float> right;
};

struct AutoCursor {
    std::vector<MdslAutoEvent> events;
    size_t idx = 0;
    float current_val = 1.0f;

    void reset(float def_val) {
        idx = 0;
        current_val = def_val;
    }

    float step(double t) {
        while (idx < events.size() && t >= events[idx].end_sec) {
            current_val = events[idx].end_val;
            ++idx;
        }
        if (idx < events.size() && t >= events[idx].start_sec) {
            const auto& ev = events[idx];
            if (ev.end_sec > ev.start_sec) {
                double alpha = (t - ev.start_sec) / (ev.end_sec - ev.start_sec);
                return ev.start_val + static_cast<float>(alpha) * (ev.end_val - ev.start_val);
            }
            return ev.end_val;
        }
        return current_val;
    }
};

struct StreamRuntime {
    int32_t stream_idx = 0;
    MdslInstrumentType type = MDSL_INST_GM;
    int gm_program = 0;
    int midi_channel = 0;
    int bus_index = 0;
    std::string vst_arg;

    fluid_settings_t* settings = nullptr;
    fluid_synth_t* synth = nullptr;
    std::vector<ScheduledMidiEvent> midi_events;
    size_t next_midi_idx = 0;

    std::vector<MdslNoteEvent> notes;
    std::vector<PreRenderedSlice> slices;
    AutoCursor vol_auto;
    AutoCursor pan_auto;

    // »ндивидуальные буферы потока дл€ параллельного рендера без блокировок
    std::vector<float> buf_l;
    std::vector<float> buf_r;

    //  эш тригонометрии панорамировани€
    float cached_pan = -999.0f;
    float cached_cos = 0.70710678f;
    float cached_sin = 0.70710678f;

    ~StreamRuntime() {
        if (synth) delete_fluid_synth(synth);
        if (settings) delete_fluid_settings(settings);
    }

    void render_chunk(MdslSynthEngine* engine, size_t start_sample, size_t frames) {
        buf_l.assign(frames, 0.0f);
        buf_r.assign(frames, 0.0f);
        size_t end_sample = start_sample + frames;
        double block_start_sec = static_cast<double>(start_sample) / MDSL_SAMPLE_RATE;

        if ((type == MDSL_INST_GM || type == MDSL_INST_GM_DRUM) && synth) {
            size_t cursor = start_sample;
            while (cursor < end_sample) {
                size_t next_stop = end_sample;
                while (next_midi_idx < midi_events.size() && midi_events[next_midi_idx].sample_pos <= cursor) {
                    const auto& ev = midi_events[next_midi_idx++];
                    if (ev.velocity > 0) fluid_synth_noteon(synth, midi_channel, ev.note, ev.velocity);
                    else fluid_synth_noteoff(synth, midi_channel, ev.note);
                }
                if (next_midi_idx < midi_events.size() && midi_events[next_midi_idx].sample_pos < next_stop) {
                    next_stop = midi_events[next_midi_idx].sample_pos;
                }
                size_t chunk = next_stop - cursor;
                if (chunk > 0) {
                    size_t offset = cursor - start_sample;
                    fluid_synth_write_float(synth, static_cast<int>(chunk),
                        buf_l.data() + offset, 0, 1,
                        buf_r.data() + offset, 0, 1);
                    cursor = next_stop;
                }
            }
            for (size_t i = 0; i < frames; ++i) {
                float mono = 0.5f * (buf_l[i] + buf_r[i]);
                buf_l[i] = mono;
                buf_r[i] = mono;
            }
        }
        else if (type == MDSL_INST_VST && engine->vst_fn && !notes.empty()) {
            engine->vst_fn(engine->vst_user_data, vst_arg.c_str(),
                notes.data(), notes.size(), block_start_sec, frames, MDSL_SAMPLE_RATE,
                buf_l.data(), buf_r.data());
        }
        else if (type == MDSL_INST_AUDIO) {
            for (const auto& sl : slices) {
                size_t sl_end = sl.start_sample + sl.left.size();
                if (sl_end <= start_sample || sl.start_sample >= end_sample) continue;
                size_t ov_start = std::max(start_sample, sl.start_sample);
                size_t ov_end = std::min(end_sample, sl_end);
                for (size_t s = ov_start; s < ov_end; ++s) {
                    buf_l[s - start_sample] += sl.left[s - sl.start_sample];
                    buf_r[s - start_sample] += sl.right[s - sl.start_sample];
                }
            }
        }

        // Ѕыстрое применение vol и pan с кэшированием cos/sin
        for (size_t i = 0; i < frames; ++i) {
            double t = block_start_sec + static_cast<double>(i) / MDSL_SAMPLE_RATE;
            float vol = vol_auto.step(t);
            float pan = std::clamp(pan_auto.step(t), -1.0f, 1.0f);
            if (pan != cached_pan) {
                cached_pan = pan;
                float angle = (pan + 1.0f) * static_cast<float>(mdsl_dsp::kPi / 4.0);
                cached_cos = std::cos(angle);
                cached_sin = std::sin(angle);
            }
            buf_l[i] *= cached_cos * vol;
            buf_r[i] *= cached_sin * vol;
        }
    }
};
struct MdslRenderStream {
    MdslSynthEngine* engine = nullptr;
    size_t total_samples = 0;
    size_t current_sample = 0;

    std::vector<StreamRuntime> runtimes;
    std::vector<std::string> bus_names;
    std::vector<MdslBusDef> bus_configs;
    std::vector<mdsl_dsp::BusProcessor> bus_processors;
    int master_bus_idx = 0;

    std::vector<std::vector<float>> bus_l, bus_r;

    void seek(double time_sec) {
        size_t target = static_cast<size_t>(std::max(0.0, time_sec) * MDSL_SAMPLE_RATE);
        current_sample = std::min(target, total_samples);

        for (auto& rt : runtimes) {
            rt.vol_auto.reset(1.0f);
            rt.pan_auto.reset(0.0f);
            rt.cached_pan = -999.0f;
            if (rt.synth) {
                fluid_synth_all_sounds_off(rt.synth, -1);
                fluid_synth_system_reset(rt.synth);
                if (rt.type == MDSL_INST_GM_DRUM) {
                    fluid_synth_bank_select(rt.synth, rt.midi_channel, 128);
                    fluid_synth_program_change(rt.synth, rt.midi_channel, 0);
                }
                else if (rt.type == MDSL_INST_GM) {
                    fluid_synth_bank_select(rt.synth, rt.midi_channel, 0);
                    fluid_synth_program_change(rt.synth, rt.midi_channel, rt.gm_program);
                }
            }
            rt.next_midi_idx = 0;
            while (rt.next_midi_idx < rt.midi_events.size() && rt.midi_events[rt.next_midi_idx].sample_pos < current_sample) {
                ++rt.next_midi_idx;
            }
        }
    }
};

extern "C" {

    MDSL_API MdslSynthHandle mdsl_synth_create(const char* sf2_path) {
        auto* eng = new MdslSynthEngine();
        if (sf2_path && sf2_path[0] != '\0') {
            std::ifstream f(sf2_path, std::ios::binary | std::ios::ate);
            if (f) {
                std::streamsize sz = f.tellg();
                f.seekg(0, std::ios::beg);
                if (sz > 0) {
                    eng->sf2_memory.resize(static_cast<size_t>(sz));
                    f.read(reinterpret_cast<char*>(eng->sf2_memory.data()), sz);
                }
            }
            else {
                eng->last_error = std::string("Cannot open SoundFont file: ") + sf2_path;
            }
        }
        return eng;
    }

    MDSL_API MdslSynthHandle mdsl_synth_create_from_memory(const uint8_t* sf2_data, size_t sf2_size) {
        auto* eng = new MdslSynthEngine();
        if (sf2_data && sf2_size > 0) {
            eng->sf2_memory.assign(sf2_data, sf2_data + sf2_size);
        }
        return eng;
    }

    MDSL_API void mdsl_synth_destroy(MdslSynthHandle engine) {
        delete engine;
    }

    MDSL_API void mdsl_synth_set_vst_callback(MdslSynthHandle engine, MdslVstRenderFn fn, void* user_data) {
        if (!engine) return;
        engine->vst_fn = fn;
        engine->vst_user_data = user_data;
    }

    MDSL_API const char* mdsl_synth_last_error(MdslSynthHandle engine) {
        return engine ? engine->last_error.c_str() : "Null engine handle";
    }

    MDSL_API MdslStreamHandle mdsl_stream_open(MdslSynthHandle engine, const MdslSongIR* ir) {
        if (!engine || !ir || ir->status.code != MDSL_OK) return nullptr;
        if (engine->sf2_memory.empty()) {
            if (engine->last_error.empty()) engine->last_error = "SoundFont (.sf2) is not loaded";
            return nullptr;
        }

        auto* st = new MdslRenderStream();
        st->engine = engine;
        double total_dur = ir->total_duration_sec + 1.5;
        st->total_samples = static_cast<size_t>(total_dur * MDSL_SAMPLE_RATE);

        std::unordered_map<std::string, int> bus_map;
        for (size_t i = 0; i < ir->bus_count; ++i) {
            int idx = static_cast<int>(st->bus_names.size());
            st->bus_names.emplace_back(ir->buses[i].id);
            st->bus_configs.push_back(ir->buses[i]);
            bus_map[ir->buses[i].id] = idx;
        }
        if (!bus_map.count("master")) {
            MdslBusDef def_master{};
            def_master.id = "master";
            def_master.norm_db = -1.0f;
            def_master.limiter = 1;
            bus_map["master"] = static_cast<int>(st->bus_names.size());
            st->bus_names.emplace_back("master");
            st->bus_configs.push_back(def_master);
        }
        st->master_bus_idx = bus_map["master"];
        st->bus_processors.resize(st->bus_names.size());
        for (size_t i = 0; i < st->bus_configs.size(); ++i) {
            st->bus_processors[i].configure(st->bus_configs[i], MDSL_SAMPLE_RATE);
        }

        std::unordered_map<std::string, MdslInstrumentDef> inst_lookup;
        for (size_t i = 0; i < ir->instrument_count; ++i) {
            inst_lookup[ir->instruments[i].id] = ir->instruments[i];
        }

        st->runtimes.resize(ir->stream_count);
        for (size_t i = 0; i < ir->stream_count; ++i) {
            const auto& sdef = ir->streams[i];
            const auto& idef = inst_lookup[sdef.inst_id];
            int b_idx = bus_map.count(sdef.bus_id) ? bus_map[sdef.bus_id] : st->master_bus_idx;

            auto& rt = st->runtimes[i];
            rt.stream_idx = static_cast<int32_t>(i);
            rt.type = idef.type;
            rt.gm_program = idef.gm_program;
            rt.bus_index = b_idx;
            rt.vst_arg = idef.arg ? idef.arg : "";
            rt.vol_auto.reset(1.0f);
            rt.pan_auto.reset(0.0f);

            if (idef.type == MDSL_INST_GM || idef.type == MDSL_INST_GM_DRUM) {
                rt.settings = new_fluid_settings();
                fluid_settings_setnum(rt.settings, "synth.sample-rate", MDSL_SAMPLE_RATE);
                fluid_settings_setnum(rt.settings, "synth.gain", 0.6);
                fluid_settings_setint(rt.settings, "synth.reverb.active", 0);
                fluid_settings_setint(rt.settings, "synth.chorus.active", 0);
                rt.synth = new_fluid_synth(rt.settings);
                if (load_sf2_into_synth(rt.synth, engine) == FLUID_FAILED) {
                    engine->last_error = "Failed to load SoundFont (.sf2) from memory";
                    delete st;
                    return nullptr;
                }
                if (idef.type == MDSL_INST_GM_DRUM) {
                    rt.midi_channel = 9;
                    fluid_synth_bank_select(rt.synth, 9, 128);
                    fluid_synth_program_change(rt.synth, 9, 0);
                }
                else {
                    rt.midi_channel = 0;
                    fluid_synth_bank_select(rt.synth, 0, 0);
                    fluid_synth_program_change(rt.synth, 0, idef.gm_program);
                }
            }
        }

        for (size_t i = 0; i < ir->note_count; ++i) {
            const auto& n = ir->notes[i];
            if (n.stream_index < 0 || static_cast<size_t>(n.stream_index) >= st->runtimes.size()) continue;
            auto& rt = st->runtimes[n.stream_index];
            rt.notes.push_back(n);
            if (rt.type == MDSL_INST_GM || rt.type == MDSL_INST_GM_DRUM) {
                size_t s0 = static_cast<size_t>(n.start_sec * MDSL_SAMPLE_RATE);
                size_t s1 = static_cast<size_t>(n.end_sec * MDSL_SAMPLE_RATE);
                rt.midi_events.push_back({ s0, n.midi_note, n.velocity });
                rt.midi_events.push_back({ s1, n.midi_note, 0 });
            }
        }

        for (size_t i = 0; i < ir->audio_slice_count; ++i) {
            const auto& sl = ir->audio_slices[i];
            if (sl.stream_index < 0 || static_cast<size_t>(sl.stream_index) >= st->runtimes.size()) continue;
            PreRenderedSlice prs{};
            prs.start_sample = static_cast<size_t>(sl.start_sec * MDSL_SAMPLE_RATE);
            extract_audio_slice_44k(sl.file_path, sl.source_offset_sec, sl.duration_sec, prs.left, prs.right);
            st->runtimes[sl.stream_index].slices.push_back(std::move(prs));
        }

        for (size_t i = 0; i < ir->automation_count; ++i) {
            const auto& a = ir->automations[i];
            if (a.stream_index < 0 || static_cast<size_t>(a.stream_index) >= st->runtimes.size()) continue;
            if (a.param == MDSL_AUTO_PAN) st->runtimes[a.stream_index].pan_auto.events.push_back(a);
            else st->runtimes[a.stream_index].vol_auto.events.push_back(a);
        }

        for (auto& rt : st->runtimes) {
            std::sort(rt.midi_events.begin(), rt.midi_events.end(), [](const ScheduledMidiEvent& a, const ScheduledMidiEvent& b) {
                return a.sample_pos < b.sample_pos;
                });
        }

        return st;
    }

    MDSL_API size_t mdsl_stream_read(MdslStreamHandle st, float* out_left, float* out_right, size_t max_frames) {
        if (!st || !out_left || !out_right || st->current_sample >= st->total_samples) return 0;

        size_t frames = std::min(max_frames, st->total_samples - st->current_sample);
        st->bus_l.resize(st->bus_names.size());
        st->bus_r.resize(st->bus_names.size());
        for (size_t b = 0; b < st->bus_names.size(); ++b) {
            st->bus_l[b].assign(frames, 0.0f);
            st->bus_r[b].assign(frames, 0.0f);
        }

        // ѕараллельный рендер всех потоков на доступных €драх CPU (если потоков > 1 и блок крупный)
        if (st->runtimes.size() > 1 && frames >= 2048) {
            std::vector<std::future<void>> tasks;
            tasks.reserve(st->runtimes.size());
            for (auto& rt : st->runtimes) {
                // VST3 плагины не всегда потокобезопасны между собой Ч вызываем их в основном потоке
                if (rt.type == MDSL_INST_VST) {
                    rt.render_chunk(st->engine, st->current_sample, frames);
                }
                else {
                    tasks.push_back(std::async(std::launch::async, [&rt, st, frames]() {
                        rt.render_chunk(st->engine, st->current_sample, frames);
                        }));
                }
            }
            for (auto& f : tasks) f.get();
        }
        else {
            for (auto& rt : st->runtimes) {
                rt.render_chunk(st->engine, st->current_sample, frames);
            }
        }

        for (const auto& rt : st->runtimes) {
            for (size_t i = 0; i < frames; ++i) {
                st->bus_l[rt.bus_index][i] += rt.buf_l[i];
                st->bus_r[rt.bus_index][i] += rt.buf_r[i];
            }
        }

        std::fill(out_left, out_left + frames, 0.0f);
        std::fill(out_right, out_right + frames, 0.0f);

        for (size_t b = 0; b < st->bus_names.size(); ++b) {
            if (static_cast<int>(b) == st->master_bus_idx) continue;
            st->bus_processors[b].process_block(st->bus_l[b].data(), st->bus_r[b].data(), frames);
            for (size_t i = 0; i < frames; ++i) {
                out_left[i] += st->bus_l[b][i];
                out_right[i] += st->bus_r[b][i];
            }
        }

        for (size_t i = 0; i < frames; ++i) {
            out_left[i] += st->bus_l[st->master_bus_idx][i];
            out_right[i] += st->bus_r[st->master_bus_idx][i];
        }
        st->bus_processors[st->master_bus_idx].process_block(out_left, out_right, frames);

        st->current_sample += frames;
        return frames;
    }

    MDSL_API size_t mdsl_stream_read_interleaved(MdslStreamHandle stream, float* out_interleaved, size_t max_frames) {
        if (!stream || !out_interleaved) return 0;
        std::vector<float> l(max_frames);
        std::vector<float> r(max_frames);
        size_t n = mdsl_stream_read(stream, l.data(), r.data(), max_frames);
        for (size_t i = 0; i < n; ++i) {
            out_interleaved[i * 2] = l[i];
            out_interleaved[i * 2 + 1] = r[i];
        }
        return n;
    }

    MDSL_API void mdsl_stream_seek(MdslStreamHandle stream, double time_sec) {
        if (stream) stream->seek(time_sec);
    }

    MDSL_API void mdsl_stream_close(MdslStreamHandle stream) {
        delete stream;
    }

    MDSL_API MdslStatus mdsl_render_ir(MdslSynthHandle engine, const MdslSongIR* ir, MdslAudioBuffer* out_buffer) {
        if (!engine || !ir || !out_buffer) {
            return { MDSL_ERR_INVALID_FORMAT, "Null pointer in mdsl_render_ir", -1 };
        }
        MdslStreamHandle st = mdsl_stream_open(engine, ir);
        if (!st) {
            return { MDSL_ERR_AUDIO_ENGINE, mdsl_synth_last_error(engine), -1 };
        }

        size_t total = st->total_samples;
        out_buffer->left = new float[total];
        out_buffer->right = new float[total];
        out_buffer->num_samples = total;
        out_buffer->sample_rate = MDSL_SAMPLE_RATE;

        size_t offset = 0;
        while (offset < total) {
            size_t n = mdsl_stream_read(st, out_buffer->left + offset, out_buffer->right + offset, 65536);
            if (n == 0) break;
            offset += n;
        }

        st->bus_processors[st->master_bus_idx].apply_offline_norm(out_buffer->left, out_buffer->right, total);
        mdsl_stream_close(st);
        return { MDSL_OK, "", -1 };
    }

    MDSL_API void mdsl_free_audio_buffer(MdslAudioBuffer* buffer) {
        if (!buffer) return;
        delete[] buffer->left;
        delete[] buffer->right;
        buffer->left = nullptr;
        buffer->right = nullptr;
        buffer->num_samples = 0;
    }

} // extern "C"
