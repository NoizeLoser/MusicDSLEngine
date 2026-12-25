#include "mdsl_vst.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VST_CALL __stdcall
#else
#include <dlfcn.h>
#define VST_CALL
#endif

namespace fs = std::filesystem;

namespace {

    using TUID = char[16];
    using tresult = int32_t;
    constexpr tresult kResultOk = 0;

    struct FUnknown {
        virtual tresult VST_CALL queryInterface(const TUID iid, void** obj) = 0;
        virtual uint32_t VST_CALL addRef() = 0;
        virtual uint32_t VST_CALL release() = 0;
    };

#pragma pack(push, 8)
    struct PClassInfo {
        TUID cid;
        int32_t cardinality;
        char category[32];
        char name[64];
    };

    struct VstEvent {
        int32_t busIndex;
        int32_t sampleOffset;
        double ppqPosition;
        uint16_t flags;
        uint16_t type; // 0 = kNoteOnEvent, 1 = kNoteOffEvent
        union {
            void* _align_ptr; // Выравнивает union на 8 байт (offset 24), как DataEvent в VST3 SDK!
            struct {
                int16_t channel;
                int16_t pitch;
                float tuning;
                float velocity;
                int32_t length;
                int32_t noteId;
            } noteOn;
            struct {
                int16_t channel;
                int16_t pitch;
                float velocity;
                int32_t noteId;
                float tuning;
            } noteOff;
        };
    };

#pragma pack(pop)
    struct IPluginFactory : public FUnknown {
        virtual tresult VST_CALL getFactoryInfo(void* info) = 0;
        virtual int32_t VST_CALL countClasses() = 0;
        virtual tresult VST_CALL getClassInfo(int32_t index, PClassInfo* info) = 0;
        virtual tresult VST_CALL createInstance(const char* cid, const char* iid, void** obj) = 0;
    };

    struct IPluginBase : public FUnknown {
        virtual tresult VST_CALL initialize(FUnknown* context) = 0;
        virtual tresult VST_CALL terminate() = 0;
    };

    struct IComponent : public IPluginBase {
        virtual tresult VST_CALL getControllerClassId(TUID classId) = 0;
        virtual tresult VST_CALL setIoMode(int32_t mode) = 0;
        virtual int32_t VST_CALL getBusCount(int32_t type, int32_t dir) = 0;
        virtual tresult VST_CALL getBusInfo(int32_t type, int32_t dir, int32_t index, void* bus) = 0;
        virtual tresult VST_CALL getRoutingInfo(void* inInfo, void* outInfo) = 0;
        virtual tresult VST_CALL activateBus(int32_t type, int32_t dir, int32_t index, uint8_t state) = 0;
        virtual tresult VST_CALL setActive(uint8_t state) = 0;
        virtual tresult VST_CALL setState(void* state) = 0;
        virtual tresult VST_CALL getState(void* state) = 0;
    };

    struct IComponentHandler : public FUnknown {
        virtual tresult VST_CALL beginEdit(uint32_t id) = 0;
        virtual tresult VST_CALL performEdit(uint32_t id, double valueNormalized) = 0;
        virtual tresult VST_CALL endEdit(uint32_t id) = 0;
        virtual tresult VST_CALL restartComponent(int32_t flags) = 0;
    };

    struct IEditController : public IPluginBase {
        virtual tresult VST_CALL setComponentState(void* state) = 0;
        virtual tresult VST_CALL setState(void* state) = 0;
        virtual tresult VST_CALL getState(void* state) = 0;
        virtual int32_t VST_CALL getParameterCount() = 0;
        virtual tresult VST_CALL getParameterInfo(int32_t paramIndex, void* info) = 0;
        virtual tresult VST_CALL getParamStringByValue(uint32_t id, double valueNormalized, void* string) = 0;
        virtual tresult VST_CALL getParamValueByString(uint32_t id, void* string, double& valueNormalized) = 0;
        virtual double VST_CALL normalizedParamToPlain(uint32_t id, double valueNormalized) = 0;
        virtual double VST_CALL plainParamToNormalized(uint32_t id, double plainValue) = 0;
        virtual double VST_CALL getParamNormalized(uint32_t id) = 0;
        virtual tresult VST_CALL setParamNormalized(uint32_t id, double value) = 0;
        virtual tresult VST_CALL setComponentHandler(IComponentHandler* handler) = 0;
    };

    struct IConnectionPoint : public FUnknown {
        virtual tresult VST_CALL connect(IConnectionPoint* other) = 0;
        virtual tresult VST_CALL disconnect(IConnectionPoint* other) = 0;
        virtual tresult VST_CALL notify(void* message) = 0;
    };
    struct ProcessSetup {
        int32_t processMode;
        int32_t symbolicSampleSize;
        int32_t maxSamplesPerBlock;
        double sampleRate;
    };

    struct AudioBusBuffers {
        int32_t numChannels;
        uint64_t silenceFlags;
        union {
            float** channelBuffers32;
            double** channelBuffers64;
        };
    };

    struct IEventList : public FUnknown {
        virtual int32_t VST_CALL getEventCount() = 0;
        virtual tresult VST_CALL getEvent(int32_t index, VstEvent& e) = 0;
        virtual tresult VST_CALL addEvent(VstEvent& e) = 0;
    };

    struct IParameterChanges : public FUnknown {
        virtual int32_t VST_CALL getParameterCount() = 0;
        virtual void* VST_CALL getParameterData(int32_t index) = 0;
        virtual void* VST_CALL addParameterData(const uint32_t& id, int32_t& index) = 0;
    };

    struct ProcessContext {
        uint32_t state;
        double sampleRate;
        int64_t projectTimeSamples;
        int64_t systemTime;
        int64_t continousTimeSamples;
        double projectTimeMusic;
        double barPositionMusic;
        double cycleStartMusic;
        double cycleEndMusic;
        double tempo;
        int32_t timeSigNumerator;
        int32_t timeSigDenominator;
        int32_t chord;
        int32_t smpteOffsetSubframes;
        int32_t frameRate;
        int32_t samplesToNextClock;
    };

    struct ProcessData {
        int32_t processMode;
        int32_t symbolicSampleSize;
        int32_t numSamples;
        int32_t numInputs;
        int32_t numOutputs;
        AudioBusBuffers* inputs;
        AudioBusBuffers* outputs;
        IParameterChanges* inputParameterChanges;
        IParameterChanges* outputParameterChanges;
        IEventList* inputEvents;
        IEventList* outputEvents;
        ProcessContext* processContext;
    };

    struct IAudioProcessor : public FUnknown {
        virtual tresult VST_CALL setBusArrangements(uint64_t* inputs, int32_t numIns, uint64_t* outputs, int32_t numOuts) = 0;
        virtual tresult VST_CALL getBusArrangement(int32_t dir, int32_t index, uint64_t& arr) = 0;
        virtual tresult VST_CALL canProcessSampleSize(int32_t symbolicSampleSize) = 0;
        virtual uint32_t VST_CALL getLatencySamples() = 0;
        virtual tresult VST_CALL setupProcessing(ProcessSetup& setup) = 0;
        virtual tresult VST_CALL setProcessing(uint8_t state) = 0;
        virtual tresult VST_CALL process(ProcessData& data) = 0;
        virtual uint32_t VST_CALL getTailSamples() = 0;
    };
    constexpr TUID kIComponentIID = {
        (char)0x31, (char)0xFF, (char)0x31, (char)0xE8,
        (char)0xD5, (char)0xF2, (char)0x01, (char)0x43,
        (char)0x92, (char)0x8E, (char)0xBB, (char)0xEE, (char)0x25, (char)0x69, (char)0x78, (char)0x02
    };
    constexpr TUID kIAudioProcessorIID = {
        (char)0x99, (char)0x3F, (char)0x04, (char)0x42,
        (char)0xDA, (char)0xB7, (char)0x3C, (char)0x45,
        (char)0xA5, (char)0x69, (char)0xE7, (char)0x9D, (char)0x9A, (char)0xAE, (char)0xC3, (char)0x3D
    };
    constexpr TUID kIEditControllerIID = {
        (char)0xB9, (char)0x77, (char)0xD7, (char)0xDC,
        (char)0xA5, (char)0x3B, (char)0xA9, (char)0x4A,
        (char)0xB0, (char)0x3B, (char)0x71, (char)0x62, (char)0xA8, (char)0xCC, (char)0x27, (char)0x22
    };
    constexpr TUID kIConnectionPointIID = {
        (char)0x46, (char)0xB0, (char)0x4D, (char)0x70,
        (char)0xBE, (char)0xC6, (char)0x1E, (char)0x4D,
        (char)0xA6, (char)0x56, (char)0xEE, (char)0xC7, (char)0x70, (char)0x3B, (char)0x4D, (char)0xA4
    };

    class DummyComponentHandler final : public IComponentHandler {
    public:
        tresult VST_CALL queryInterface(const TUID, void**) override { return -1; }
        uint32_t VST_CALL addRef() override { return 1; }
        uint32_t VST_CALL release() override { return 1; }
        tresult VST_CALL beginEdit(uint32_t) override { return kResultOk; }
        tresult VST_CALL performEdit(uint32_t, double) override { return kResultOk; }
        tresult VST_CALL endEdit(uint32_t) override { return kResultOk; }
        tresult VST_CALL restartComponent(int32_t) override { return kResultOk; }
    };

    class DummyParameterChanges final : public IParameterChanges {
    public:
        tresult VST_CALL queryInterface(const TUID, void**) override { return -1; }
        uint32_t VST_CALL addRef() override { return 1; }
        uint32_t VST_CALL release() override { return 1; }
        int32_t VST_CALL getParameterCount() override { return 0; }
        void* VST_CALL getParameterData(int32_t) override { return nullptr; }
        void* VST_CALL addParameterData(const uint32_t&, int32_t&) override { return nullptr; }
    };

    class SimpleEventList final : public IEventList {
    public:
        std::vector<VstEvent> events;
        tresult VST_CALL queryInterface(const TUID, void**) override { return -1; }
        uint32_t VST_CALL addRef() override { return 1; }
        uint32_t VST_CALL release() override { return 1; }
        int32_t VST_CALL getEventCount() override { return static_cast<int32_t>(events.size()); }
        tresult VST_CALL getEvent(int32_t index, VstEvent& e) override {
            if (index < 0 || static_cast<size_t>(index) >= events.size()) return -1;
            e = events[index];
            return kResultOk;
        }
        tresult VST_CALL addEvent(VstEvent& e) override { events.push_back(e); return kResultOk; }
    };

    struct LoadedVstPlugin {
#if defined(_WIN32)
        HMODULE lib = nullptr;
#else
        void* lib = nullptr;
#endif
        IPluginFactory* factory = nullptr;
        IComponent* component = nullptr;
        IEditController* controller = nullptr;
        IAudioProcessor* processor = nullptr;
        DummyComponentHandler handler;
        int32_t num_audio_inputs = 0;
        int32_t num_audio_outputs = 1;
        bool ready = false;

        ~LoadedVstPlugin() {
            if (processor) { processor->setProcessing(0); processor->release(); }
            if (component) { component->setActive(0); }
            if (controller) { controller->terminate(); controller->release(); }
            if (component) { component->terminate(); component->release(); }
            if (factory) factory->release();
#if defined(_WIN32)
            if (lib) FreeLibrary(lib);
#else
            if (lib) dlclose(lib);
#endif
        }
    };

} // namespace
struct MdslVstHost {
    fs::path plugins_base_dir;
    MdslVstResolveFn resolve_fn = nullptr;
    void* resolve_user_data = nullptr;
    std::string last_error;
    std::unordered_map<std::string, std::unique_ptr<LoadedVstPlugin>> cache;

    static fs::path unwrap_vst3_bundle(const fs::path& p) {
        if (fs::is_directory(p) && p.extension() == ".vst3") {
            std::string stem = p.stem().string();
#if defined(_WIN32)
            fs::path inner = p / "Contents" / "x86_64-win" / (stem + ".vst3");
#else
            fs::path inner = p / "Contents" / "x86_64-linux" / (stem + ".so");
#endif
            if (fs::exists(inner)) return inner;
        }
        return p;
    }

    fs::path resolve_plugin_path(const char* raw_name) {
        std::string name_str = raw_name ? raw_name : "";
        std::string low = name_str;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return std::tolower(c); });

        fs::path candidate;
        if (low == "surge" || low == "surgext" || low == "surge xt") {
            candidate = plugins_base_dir / "Surge XT.vst3";
        }
        else if (low == "tonewerk") {
            candidate = plugins_base_dir / "ToneWerk-0.5.4-Windows" / "VST3" / "ToneWerk.vst3";
        }
        else {
            fs::path raw_p(name_str);
            if (raw_p.is_absolute()) {
                candidate = raw_p;
            }
            else {
                fs::path direct = plugins_base_dir / raw_p;
                if (fs::exists(direct)) {
                    candidate = direct;
                }
                else {
                    auto it = raw_p.begin();
                    if (it != raw_p.end() && (*it == "plugins" || *it == "Plugins")) {
                        fs::path stripped;
                        for (++it; it != raw_p.end(); ++it) stripped /= *it;
                        if (fs::exists(plugins_base_dir / stripped)) {
                            candidate = plugins_base_dir / stripped;
                        }
                    }
                    if (candidate.empty()) candidate = direct;
                }
            }
        }

        candidate = unwrap_vst3_bundle(candidate);
        if (fs::exists(candidate)) return candidate;

        if (resolve_fn) {
            char buf[2048] = { 0 };
            if (resolve_fn(resolve_user_data, name_str.c_str(), buf, sizeof(buf)) != 0 && buf[0] != '\0') {
                fs::path from_editor = unwrap_vst3_bundle(fs::path(buf));
                if (fs::exists(from_editor)) return from_editor;
            }
        }
        return candidate;
    }
    LoadedVstPlugin* get_or_load(const char* name_or_path, uintptr_t stream_tag = 0) {
        fs::path bin_path = resolve_plugin_path(name_or_path);
        std::string key = bin_path.string() + "#" + std::to_string(stream_tag);

        if (auto it = cache.find(key); it != cache.end()) return it->second.get();
        if (!fs::exists(bin_path)) {
            last_error = "VST3 plugin not found: " + bin_path.string();
            return nullptr;
        }

        auto plug = std::make_unique<LoadedVstPlugin>();
        using GetFactoryFn = IPluginFactory * (VST_CALL*)();
        GetFactoryFn get_factory = nullptr;

#if defined(_WIN32)
        plug->lib = LoadLibraryExW(bin_path.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (plug->lib) {
            using InitDllFn = bool (VST_CALL*)();
            if (auto init_fn = reinterpret_cast<InitDllFn>(GetProcAddress(plug->lib, "InitDll"))) init_fn();
            get_factory = reinterpret_cast<GetFactoryFn>(GetProcAddress(plug->lib, "GetPluginFactory"));
        }
#else
        plug->lib = dlopen(bin_path.c_str(), RTLD_LAZY);
        if (plug->lib) {
            using ModuleEntryFn = bool (*)(void*);
            if (auto entry_fn = reinterpret_cast<ModuleEntryFn>(dlsym(plug->lib, "ModuleEntry"))) entry_fn(plug->lib);
            get_factory = reinterpret_cast<GetFactoryFn>(dlsym(plug->lib, "GetPluginFactory"));
        }
#endif
        if (!get_factory) { last_error = "Failed to load VST3 library: " + key; return nullptr; }
        plug->factory = get_factory();
        if (!plug->factory) { last_error = "GetPluginFactory returned null: " + key; return nullptr; }

        int32_t count = plug->factory->countClasses();
        for (int32_t i = 0; i < count; ++i) {
            PClassInfo info{};
            if (plug->factory->getClassInfo(i, &info) == kResultOk &&
                std::strncmp(info.category, "Audio Module Class", 18) == 0) {
                if (plug->factory->createInstance(info.cid, kIComponentIID, reinterpret_cast<void**>(&plug->component)) == kResultOk && plug->component) break;
            }
        }
        if (!plug->component) { last_error = "No Audio Module Class inside VST3: " + key; return nullptr; }

        plug->component->initialize(nullptr);
        if (plug->component->queryInterface(kIEditControllerIID, reinterpret_cast<void**>(&plug->controller)) != kResultOk) {
            TUID ctrl_cid{};
            if (plug->component->getControllerClassId(ctrl_cid) == kResultOk) {
                plug->factory->createInstance(ctrl_cid, kIEditControllerIID, reinterpret_cast<void**>(&plug->controller));
            }
        }
        if (plug->controller) {
            if (reinterpret_cast<void*>(plug->controller) != reinterpret_cast<void*>(plug->component)) {
                plug->controller->initialize(nullptr);
            }
            plug->controller->setComponentHandler(&plug->handler);
            IConnectionPoint* comp_cp = nullptr, * ctrl_cp = nullptr;
            plug->component->queryInterface(kIConnectionPointIID, reinterpret_cast<void**>(&comp_cp));
            plug->controller->queryInterface(kIConnectionPointIID, reinterpret_cast<void**>(&ctrl_cp));
            if (comp_cp && ctrl_cp) { comp_cp->connect(ctrl_cp); ctrl_cp->connect(comp_cp); }
            if (comp_cp) comp_cp->release();
            if (ctrl_cp) ctrl_cp->release();
        }

        plug->component->queryInterface(kIAudioProcessorIID, reinterpret_cast<void**>(&plug->processor));
        if (!plug->processor) { last_error = "VST3 does not implement IAudioProcessor: " + key; return nullptr; }

        plug->num_audio_inputs = plug->component->getBusCount(0, 0);
        plug->num_audio_outputs = plug->component->getBusCount(0, 1);
        uint64_t in_arr = 0x3, out_arr = 0x3;
        plug->processor->setBusArrangements(
            plug->num_audio_inputs > 0 ? &in_arr : nullptr, plug->num_audio_inputs > 0 ? 1 : 0,
            plug->num_audio_outputs > 0 ? &out_arr : nullptr, plug->num_audio_outputs > 0 ? 1 : 0
        );

        ProcessSetup setup{ 0, 0, 4096, static_cast<double>(MDSL_SAMPLE_RATE) };
        plug->processor->setupProcessing(setup);
        if (plug->num_audio_inputs > 0) plug->component->activateBus(0, 0, 0, 1);
        if (plug->num_audio_outputs > 0) plug->component->activateBus(0, 1, 0, 1);
        if (plug->component->getBusCount(1, 0) > 0) plug->component->activateBus(1, 0, 0, 1);

        plug->component->setActive(1);
        plug->processor->setProcessing(1);

#if defined(_WIN32)
        // Даём JUCE MessageManager завершить асинхронную загрузку сэмплов/пресетов в текущем потоке
        MSG msg{};
        for (int spin = 0; spin < 50; ++spin) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(2);
        }
#endif
        plug->ready = true;


        LoadedVstPlugin* ptr = plug.get();
        cache[key] = std::move(plug);
        return ptr;
    }
};
static int32_t vst_render_callback(
    void* user_data,
    const char* vst_path,
    const MdslNoteEvent* notes,
    size_t note_count,
    double start_sec,
    size_t num_frames,
    int32_t sample_rate,
    float* out_left,
    float* out_right
) {
    auto* host = static_cast<MdslVstHost*>(user_data);
    if (!host || !out_left || !out_right) return -1;

    LoadedVstPlugin* plug = host->get_or_load(vst_path, reinterpret_cast<uintptr_t>(notes));
    if (!plug || !plug->ready) return -1;

    // При старте нового рендера (0.0 сек) чисто сбрасываем огибающие и хвосты плагина
    if (start_sec == 0.0) {
        plug->processor->setProcessing(0);
        plug->processor->setProcessing(1);
    }

    DummyParameterChanges dummy_params, dummy_out_params;
    SimpleEventList dummy_out_events;

    const size_t kMaxChunk = 2048;
    std::vector<float> silent_in_l(kMaxChunk, 0.0f);
    std::vector<float> silent_in_r(kMaxChunk, 0.0f);
    float* in_chans[2] = { silent_in_l.data(), silent_in_r.data() };
    AudioBusBuffers in_bus{ 2, 0x3, {in_chans} };

    size_t offset = 0;
    while (offset < num_frames) {
        size_t rem = num_frames - offset;
        size_t chunk = (rem < kMaxChunk) ? rem : kMaxChunk;
        double chunk_start_sec = start_sec + static_cast<double>(offset) / sample_rate;
        double chunk_end_sec = chunk_start_sec + static_cast<double>(chunk) / sample_rate;

        std::memset(out_left + offset, 0, chunk * sizeof(float));
        std::memset(out_right + offset, 0, chunk * sizeof(float));

        SimpleEventList ev_list;
        for (size_t i = 0; i < note_count; ++i) {
            const auto& n = notes[i];
            int32_t nid = static_cast<int32_t>(i + 1);
            if (n.end_sec >= chunk_start_sec && n.end_sec < chunk_end_sec) {
                VstEvent ev{};
                ev.sampleOffset = static_cast<int32_t>((n.end_sec - chunk_start_sec) * sample_rate);
                ev.flags = 1;
                ev.type = 1; // NoteOff
                ev.noteOff = { 0, static_cast<int16_t>(n.midi_note), 0.0f, nid, 0.0f };
                ev_list.addEvent(ev);
            }
            if (n.start_sec >= chunk_start_sec && n.start_sec < chunk_end_sec) {
                VstEvent ev{};
                ev.sampleOffset = static_cast<int32_t>((n.start_sec - chunk_start_sec) * sample_rate);
                ev.flags = 1;
                ev.type = 0; // NoteOn
                ev.noteOn = { 0, static_cast<int16_t>(n.midi_note), 0.0f, n.velocity / 127.0f, 0, nid };
                ev_list.addEvent(ev);
            }
        }

        // Сортируем по времени сэмпла; при совпадении сэмпла NoteOff (type=1) идёт РАНЬШЕ NoteOn (type=0)
        std::sort(ev_list.events.begin(), ev_list.events.end(), [](const VstEvent& a, const VstEvent& b) {
            if (a.sampleOffset != b.sampleOffset) return a.sampleOffset < b.sampleOffset;
            return a.type > b.type;
            });


        float* out_chans[2] = { out_left + offset, out_right + offset };
        AudioBusBuffers out_bus{ 2, 0, {out_chans} };

        ProcessContext pctx{};
        pctx.state = 1 | (1 << 10);
        pctx.sampleRate = static_cast<double>(sample_rate);
        pctx.projectTimeSamples = static_cast<int64_t>(chunk_start_sec * sample_rate);
        pctx.tempo = 120.0;

        ProcessData pdata{};
        pdata.processMode = 0;
        pdata.symbolicSampleSize = 0;
        pdata.numSamples = static_cast<int32_t>(chunk);
        pdata.numInputs = (plug->num_audio_inputs > 0) ? 1 : 0;
        pdata.numOutputs = (plug->num_audio_outputs > 0) ? 1 : 0;
        pdata.inputs = (plug->num_audio_inputs > 0) ? &in_bus : nullptr;
        pdata.outputs = (plug->num_audio_outputs > 0) ? &out_bus : nullptr;
        pdata.inputParameterChanges = &dummy_params;
        pdata.outputParameterChanges = &dummy_out_params;
        pdata.inputEvents = &ev_list;
        pdata.outputEvents = &dummy_out_events;
        pdata.processContext = &pctx;

        if (plug->processor->process(pdata) != kResultOk) {
            host->last_error = "IAudioProcessor::process failed";
            return -1;
        }
        offset += chunk;
    }
    return 0;
}

extern "C" {

    MDSL_API MdslVstHostHandle mdsl_vst_create_host(const char* plugins_base_dir) {
        auto* h = new MdslVstHost();
        h->plugins_base_dir = (plugins_base_dir && plugins_base_dir[0] != '\0')
            ? fs::path(plugins_base_dir) : (fs::current_path() / "plugins");
        return h;
    }

    MDSL_API void mdsl_vst_set_base_dir(MdslVstHostHandle host, const char* plugins_base_dir) {
        if (host && plugins_base_dir) host->plugins_base_dir = fs::path(plugins_base_dir);
    }

    MDSL_API void mdsl_vst_set_resolve_callback(MdslVstHostHandle host, MdslVstResolveFn fn, void* user_data) {
        if (!host) return;
        host->resolve_fn = fn;
        host->resolve_user_data = user_data;
    }

    MDSL_API const char* mdsl_vst_last_error(MdslVstHostHandle host) {
        return host ? host->last_error.c_str() : "Null VST host handle";
    }

    MDSL_API MdslVstRenderFn mdsl_vst_get_render_callback(void) { return &vst_render_callback; }

    MDSL_API MdslStatus mdsl_vst_preload(MdslVstHostHandle host, const char* vst_name_or_path) {
        if (!host) return { MDSL_ERR_INVALID_FORMAT, "Null VST host handle", -1 };
        if (!host->get_or_load(vst_name_or_path)) return { MDSL_ERR_AUDIO_ENGINE, host->last_error.c_str(), -1 };
        return { MDSL_OK, "", -1 };
    }

    MDSL_API void mdsl_vst_destroy_host(MdslVstHostHandle host) { delete host; }

} // extern "C"
