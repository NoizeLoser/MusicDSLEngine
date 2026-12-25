#include "mdsl_parser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <deque>

namespace {

    struct ParseError : public std::runtime_error {
        int32_t code;
        int32_t line;
        ParseError(int32_t c, const std::string& msg, int32_t ln = -1)
            : std::runtime_error(msg), code(c), line(ln) {}
    };

    struct IrStorage {
        std::string error_msg;
        std::deque<std::string> string_pool;

        std::vector<MdslInstrumentDef> instruments;
        std::vector<MdslBusDef> buses;
        std::vector<MdslStreamDef> streams;
        std::vector<MdslNoteEvent> notes;
        std::vector<MdslAutoEvent> automations;
        std::vector<MdslAudioSliceEvent> audio_slices;

        std::vector<MdslKeyValueDef> aliases;
        std::vector<MdslSceneDef> scenes;
        std::vector<std::vector<const char*>> scene_line_ptrs;
        std::vector<const char*> root_cmd_ptrs;

        const char* intern(std::string_view sv) {
            string_pool.emplace_back(sv);
            return string_pool.back().c_str();
        }
    };

    std::string_view trim(std::string_view sv) {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
        return sv;
    }

    std::vector<std::string_view> split_ws(std::string_view sv) {
        std::vector<std::string_view> out;
        size_t i = 0;
        while (i < sv.size()) {
            while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
            if (i >= sv.size()) break;
            size_t start = i;
            int bracket_depth = 0;
            while (i < sv.size()) {
                if (sv[i] == '[') ++bracket_depth;
                else if (sv[i] == ']' && bracket_depth > 0) --bracket_depth;
                else if (bracket_depth == 0 && std::isspace(static_cast<unsigned char>(sv[i]))) break;
                ++i;
            }
            out.push_back(sv.substr(start, i - start));
        }
        return out;
    }


    int drum_note(char c) {
        switch (std::toupper(static_cast<unsigned char>(c))) {
        case 'K': return 36;
        case 'S': return 38;
        case 'H': return 42;
        case 'O': return 46;
        case 'C': return 49;
        case 'T': return 45;
        default: return -1;
        }
    }

    const std::vector<int>& get_chord_intervals(std::string_view chord) {
        static const std::unordered_map<std::string_view, std::vector<int>> chords = {
            {"", {0}}, {"maj", {0, 4, 7}}, {"M", {0, 4, 7}},
            {"min", {0, 3, 7}}, {"m", {0, 3, 7}},
            {"dim", {0, 3, 6}}, {"aug", {0, 4, 8}},
            {"7", {0, 4, 7, 10}}, {"maj7", {0, 4, 7, 11}},
            {"min7", {0, 3, 7, 10}}, {"m7", {0, 3, 7, 10}},
            {"sus2", {0, 2, 7}}, {"sus4", {0, 5, 7}},
            {"pow", {0, 7, 12}}, {"5", {0, 7}}
        };
        auto it = chords.find(chord);
        if (it == chords.end()) {
            throw ParseError(MDSL_ERR_SYNTAX, "Unknown chord type: '" + std::string(chord) + "'");
        }
        return it->second;
    }
    bool parse_single_note_token(std::string_view tok, int& out_midi, std::string_view& out_chord) {
        if (tok.size() < 2) return false;
        char note_ch = static_cast<char>(std::toupper(static_cast<unsigned char>(tok[0])));
        int base = -1;
        switch (note_ch) {
        case 'C': base = 0; break;
        case 'D': base = 2; break;
        case 'E': base = 4; break;
        case 'F': base = 5; break;
        case 'G': base = 7; break;
        case 'A': base = 9; break;
        case 'B': base = 11; break;
        default: return false;
        }

        size_t idx = 1;
        if (idx < tok.size() && (tok[idx] == '#' || tok[idx] == 'b')) {
            base += (tok[idx] == '#') ? 1 : -1;
            ++idx;
        }

        if (idx >= tok.size() || !std::isdigit(static_cast<unsigned char>(tok[idx]))) {
            return false;
        }
        int octave = tok[idx] - '0';
        ++idx;

        if (idx < tok.size() && tok[idx] == '_') ++idx;
        out_chord = tok.substr(idx);
        out_midi = (octave + 1) * 12 + base;
        return out_midi >= 0 && out_midi <= 127;
    }

    std::string midi_to_note_name(int midi_num) {
        static const char* names[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        midi_num = std::clamp(midi_num, 0, 127);
        int octave = (midi_num / 12) - 1;
        int pitch = midi_num % 12;
        return std::string(names[pitch]) + std::to_string(octave);
    }

    std::string transpose_token(std::string_view tok, int semitones) {
        if (semitones == 0 || tok == "_" || tok.front() == '[' || tok.front() == '@') {
            return std::string(tok);
        }
        size_t colon = tok.find(':');
        if (colon == std::string_view::npos) return std::string(tok);

        std::string_view pitch_part = tok.substr(0, colon);
        std::string_view suffix = tok.substr(colon + 1);

        std::string result;
        size_t start = 0;
        while (start <= pitch_part.size()) {
            size_t plus = pitch_part.find('+', start);
            std::string_view sub = trim(plus == std::string_view::npos
                ? pitch_part.substr(start)
                : pitch_part.substr(start, plus - start));

            if (!result.empty()) result.push_back('+');

            if (sub.size() == 1 && drum_note(sub[0]) >= 0) {
                result.append(sub);
            }
            else {
                int midi_num = 0;
                std::string_view chord;
                if (parse_single_note_token(sub, midi_num, chord)) {
                    result += midi_to_note_name(midi_num + semitones);
                    result.append(chord);
                }
                else {
                    result.append(sub);
                }
            }
            if (plus == std::string_view::npos) break;
            start = plus + 1;
        }
        result.push_back(':');
        result.append(suffix);
        return result;
    }
    std::vector<int> parse_pitches(std::string_view pitch_str, bool is_drum) {
        if (pitch_str == "_") return {};
        std::set<int> notes;
        size_t start = 0;
        while (start <= pitch_str.size()) {
            size_t plus = pitch_str.find('+', start);
            std::string_view part = trim(plus == std::string_view::npos
                ? pitch_str.substr(start)
                : pitch_str.substr(start, plus - start));

            if (is_drum && part.size() == 1 && drum_note(part[0]) >= 0) {
                notes.insert(drum_note(part[0]));
            }
            else {
                int root = 0;
                std::string_view chord;
                if (!parse_single_note_token(part, root, chord)) {
                    throw ParseError(MDSL_ERR_SYNTAX, "Invalid note or chord: '" + std::string(part) + "'");
                }
                for (int iv : get_chord_intervals(chord)) {
                    int n = root + iv;
                    if (n >= 0 && n <= 127) notes.insert(n);
                }
            }
            if (plus == std::string_view::npos) break;
            start = plus + 1;
        }
        return { notes.begin(), notes.end() };
    }

    struct CallSpec {
        std::string name;
        int transpose = 0;
        std::string overrides_raw;
        int velocity = -1;
        int repeat = 1;
    };

    bool parse_call_syntax(std::string_view tok, CallSpec& out) {
        if (tok.size() < 2 || tok[0] != '$') return false;
        size_t i = 1;
        while (i < tok.size() && (std::isalnum(static_cast<unsigned char>(tok[i])) || tok[i] == '_')) {
            ++i;
        }
        if (i == 1) return false;
        out.name = std::string(tok.substr(1, i - 1));

        if (i < tok.size() && tok[i] == '(') {
            size_t close = tok.find(')', i + 1);
            if (close == std::string_view::npos) return false;
            out.transpose = std::stoi(std::string(tok.substr(i + 1, close - i - 1)));
            i = close + 1;
        }
        if (i < tok.size() && tok[i] == '[') {
            size_t close = tok.find(']', i + 1);
            if (close == std::string_view::npos) return false;
            out.overrides_raw = std::string(tok.substr(i + 1, close - i - 1));
            i = close + 1;
        }
        if (i < tok.size() && tok[i] == '@') {
            size_t start = ++i;
            while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i]))) ++i;
            if (start == i) return false;
            out.velocity = std::stoi(std::string(tok.substr(start, i - start)));
        }
        if (i < tok.size() && tok[i] == '*') {
            size_t start = ++i;
            while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i]))) ++i;
            if (start == i) return false;
            out.repeat = std::stoi(std::string(tok.substr(start, i - start)));
        }
        return i == tok.size();
    }

    std::unordered_map<std::string, float> parse_override_params(std::string_view param_str) {
        std::unordered_map<std::string, float> res;
        size_t i = 0;
        while (i < param_str.size()) {
            while (i < param_str.size() && (param_str[i] == ',' || param_str[i] == ';' || std::isspace(static_cast<unsigned char>(param_str[i])))) {
                ++i;
            }
            if (i >= param_str.size()) break;
            size_t start = i;
            while (i < param_str.size() && param_str[i] != ',' && param_str[i] != ';' && !std::isspace(static_cast<unsigned char>(param_str[i]))) {
                ++i;
            }
            std::string_view item = param_str.substr(start, i - start);
            size_t colon = item.find(':');
            if (colon != std::string_view::npos) {
                std::string k(trim(item.substr(0, colon)));
                float v = std::stof(std::string(trim(item.substr(colon + 1))));
                res[k] = v;
            }
        }
        return res;
    }
    std::string expand_loops(std::string_view raw_text) {
        std::string text(raw_text);
        for (char& c : text) {
            if (c == '|') c = ' ';
        }

        size_t search_from = 0;
        while (true) {
            size_t close = text.find(')', search_from);
            if (close == std::string::npos) break;

            size_t open = text.rfind('(', close);
            if (open == std::string::npos) {
                throw ParseError(MDSL_ERR_SYNTAX, "Unmatched closing parenthesis ')'");
            }

            // Если перед '(' не пробел и не начало строки — это модификатор вроде $riff(+2), пропускаем!
            if (open > 0 && !std::isspace(static_cast<unsigned char>(text[open - 1]))) {
                search_from = close + 1;
                continue;
            }

            int repeat = 1;
            size_t after_end = close + 1;
            if (after_end < text.size() && text[after_end] == '*') {
                size_t num_start = after_end + 1;
                size_t num_end = num_start;
                while (num_end < text.size() && std::isdigit(static_cast<unsigned char>(text[num_end]))) {
                    ++num_end;
                }
                if (num_end == num_start) {
                    throw ParseError(MDSL_ERR_SYNTAX, "Expected repeat count after ')*'");
                }
                repeat = std::stoi(text.substr(num_start, num_end - num_start));
                after_end = num_end;
            }

            std::string inner = std::string(trim(std::string_view(text).substr(open + 1, close - open - 1)));
            std::string expanded = " ";
            for (int r = 0; r < repeat; ++r) {
                expanded += inner;
                expanded += " ";
            }
            text.replace(open, after_end - open, expanded);
            search_from = 0;
        }
        return text;
    }


    struct ExpandedToken {
        enum Kind { TOKEN, PUSH_CTX, POP_CTX } kind = TOKEN;
        std::string text;
        std::unordered_map<std::string, float> ctx;
    };

    struct PlayableTrack {
        double start_beat;
        std::string command;
        int transpose;
        std::unordered_map<std::string, float> overrides;
    };

    class CompilerContext {
    public:
        double bpm = 120.0;
        std::unordered_map<std::string, MdslInstrumentDef> inst_map;
        std::unordered_map<std::string, std::string> aliases;
        std::unordered_map<std::string, std::vector<std::string>> scenes;

        std::vector<ExpandedToken> expand_note_tokens(
            std::string_view raw_text,
            int transpose = 0,
            const std::unordered_map<std::string, float>& overrides = {},
            int vel_override = -1,
            const std::unordered_set<std::string>& visited = {}
        ) {
            std::string flat = expand_loops(raw_text);
            std::vector<ExpandedToken> result;

            for (std::string_view tok : split_ws(flat)) {
                if (tok.front() == '$') {
                    CallSpec call;
                    if (!parse_call_syntax(tok, call)) {
                        throw ParseError(MDSL_ERR_SYNTAX, "Invalid alias call syntax: '" + std::string(tok) + "'");
                    }
                    auto it = aliases.find(call.name);
                    if (it == aliases.end()) {
                        throw ParseError(MDSL_ERR_UNKNOWN_SYMBOL, "Unknown alias: $" + call.name);
                    }
                    if (visited.count(call.name)) {
                        throw ParseError(MDSL_ERR_RECURSION, "Infinite recursion detected: $" + call.name);
                    }

                    int sub_tr = transpose + call.transpose;
                    auto sub_ov = overrides;
                    for (const auto& [k, v] : parse_override_params(call.overrides_raw)) {
                        sub_ov[k] = v;
                    }
                    int sub_vel = (call.velocity >= 0) ? call.velocity : vel_override;
                    auto next_visited = visited;
                    next_visited.insert(call.name);

                    for (int r = 0; r < call.repeat; ++r) {
                        auto sub_tokens = expand_note_tokens(it->second, sub_tr, sub_ov, sub_vel, next_visited);
                        if (!sub_ov.empty()) {
                            result.push_back({ ExpandedToken::PUSH_CTX, "", sub_ov });
                            result.insert(result.end(), sub_tokens.begin(), sub_tokens.end());
                            result.push_back({ ExpandedToken::POP_CTX, "", {} });
                        }
                        else {
                            result.insert(result.end(), sub_tokens.begin(), sub_tokens.end());
                        }
                    }
                    continue;
                }

                int rep = 1;
                std::string_view base_tok = tok;
                if (base_tok.front() != '[') {
                    size_t star = base_tok.rfind('*');
                    if (star != std::string_view::npos) {
                        rep = std::stoi(std::string(base_tok.substr(star + 1)));
                        base_tok = base_tok.substr(0, star);
                    }
                }

                std::string shifted = transpose_token(base_tok, transpose);
                if (vel_override >= 0 && shifted.find(':') != std::string::npos &&
                    shifted.find('@') == std::string::npos && shifted.front() != '[') {
                    shifted += "@" + std::to_string(vel_override);
                }

                for (int r = 0; r < rep; ++r) {
                    result.push_back({ ExpandedToken::TOKEN, shifted, {} });
                }
            }
            return result;
        }
        double estimate_track_beats(std::string_view track_body, int transpose) {
            double sec_per_beat = 60.0 / bpm;
            auto tokens = expand_note_tokens(track_body, transpose);
            double beats = 0.0;

            for (const auto& et : tokens) {
                if (et.kind != ExpandedToken::TOKEN) continue;
                std::string_view tok = et.text;
                if (tok.front() == '[' && tok.back() == ']') continue;

                if (tok.front() != '@') {
                    size_t at = tok.rfind('@');
                    if (at != std::string_view::npos) tok = tok.substr(0, at);
                }
                size_t colon = tok.rfind(':');
                if (colon == std::string_view::npos) {
                    throw ParseError(MDSL_ERR_SYNTAX, "Expected duration after ':' in token: '" + std::string(tok) + "'");
                }
                std::string_view dur_str = tok.substr(colon + 1);
                while (!dur_str.empty() && (dur_str.back() == '.' || dur_str.back() == '~')) {
                    dur_str.remove_suffix(1);
                }
                if (!dur_str.empty() && dur_str.back() == 's') {
                    double sec = std::stod(std::string(dur_str.substr(0, dur_str.size() - 1)));
                    beats += sec / sec_per_beat;
                }
                else {
                    beats += std::stod(std::string(dur_str));
                }
            }
            return beats;
        }

        double flatten_scenes(
            const std::vector<std::string>& commands,
            double start_beat,
            int transpose,
            const std::unordered_map<std::string, float>& overrides,
            const std::unordered_set<std::string>& visited,
            std::vector<PlayableTrack>& out_tracks
        ) {
            double cursor_beat = start_beat;
            double max_end = start_beat;

            for (const auto& cmd : commands) {
                if (cmd.front() == '>') {
                    size_t pipe = cmd.find('|');
                    if (pipe == std::string::npos) {
                        throw ParseError(MDSL_ERR_SYNTAX, "Missing '|' separator in track: '" + cmd + "'");
                    }
                    out_tracks.push_back({ cursor_beat, cmd, transpose, overrides });
                    double dur = estimate_track_beats(std::string_view(cmd).substr(pipe + 1), transpose);
                    max_end = std::max(max_end, cursor_beat + dur);
                }
                else if (cmd.front() == '$') {
                    CallSpec call;
                    if (!parse_call_syntax(trim(cmd), call)) {
                        throw ParseError(MDSL_ERR_SYNTAX, "Invalid scene call syntax: '" + cmd + "'");
                    }
                    auto it = scenes.find(call.name);
                    if (it == scenes.end()) {
                        throw ParseError(MDSL_ERR_UNKNOWN_SYMBOL, "Scene '$" + call.name + "' not found");
                    }
                    if (visited.count(call.name)) {
                        throw ParseError(MDSL_ERR_RECURSION, "Scene recursion loop detected: '$" + call.name + "'");
                    }

                    int sub_tr = transpose + call.transpose;
                    auto sub_ov = overrides;
                    for (const auto& [k, v] : parse_override_params(call.overrides_raw)) {
                        sub_ov[k] = v;
                    }
                    auto next_visited = visited;
                    next_visited.insert(call.name);

                    for (int r = 0; r < call.repeat; ++r) {
                        double end_beat = flatten_scenes(it->second, cursor_beat, sub_tr, sub_ov, next_visited, out_tracks);
                        cursor_beat = end_beat;
                        max_end = std::max(max_end, end_beat);
                    }
                }
            }
            return max_end;
        }
    };

    double parse_offset_seconds(std::string_view offset_str) {
        if (!offset_str.empty() && offset_str.front() == '@') offset_str.remove_prefix(1);
        if (!offset_str.empty() && offset_str.back() == 's') offset_str.remove_suffix(1);
        size_t colon = offset_str.find(':');
        if (colon != std::string_view::npos) {
            double mins = std::stod(std::string(offset_str.substr(0, colon)));
            double secs = std::stod(std::string(offset_str.substr(colon + 1)));
            return mins * 60.0 + secs;
        }
        return std::stod(std::string(offset_str));
    }

} // namespace
extern "C" {

    MDSL_API MdslSongIR* mdsl_parse_text(const char* source_code) {
        auto* ir = new MdslSongIR{};
        auto* storage = new IrStorage();
        ir->_internal_owner = storage;
        ir->bpm = 120.0;

        if (!source_code) {
            storage->error_msg = "Null source_code pointer";
            ir->status = { MDSL_ERR_SYNTAX, storage->error_msg.c_str(), -1 };
            return ir;
        }

        try {
            CompilerContext ctx;

            struct RawLine { int line_num; std::string text; };
            std::vector<RawLine> lines;
            std::string_view src(source_code);
            size_t pos = 0;
            int line_no = 1;

            while (pos <= src.size()) {
                size_t nl = src.find('\n', pos);
                std::string_view raw = (nl == std::string_view::npos) ? src.substr(pos) : src.substr(pos, nl - pos);
                if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);

                size_t comment_pos = std::string_view::npos;
                for (size_t k = 0; k < raw.size(); ++k) {
                    if (raw[k] == '#' && (k == 0 || std::isspace(static_cast<unsigned char>(raw[k - 1])))) {
                        comment_pos = k;
                        break;
                    }
                }
                if (comment_pos != std::string_view::npos) {
                    raw = raw.substr(0, comment_pos);
                }
                raw = trim(raw);
                if (!raw.empty()) {
                    lines.push_back({ line_no, std::string(raw) });
                }
                if (nl == std::string_view::npos) break;
                pos = nl + 1;
                ++line_no;
            }

            std::vector<std::string> root_commands;
            for (size_t i = 0; i < lines.size(); ++i) {
                const auto& ln = lines[i];
                std::string_view line = ln.text;

                if (line.front() == '!') {
                    ctx.bpm = std::stod(std::string(trim(line.substr(1))));
                    ir->bpm = ctx.bpm;
                }
                else if (line.front() == '@') {
                    size_t eq = line.find('=');
                    if (eq == std::string_view::npos) throw ParseError(MDSL_ERR_SYNTAX, "Expected '=' in instrument declaration", ln.line_num);
                    std::string id(trim(line.substr(1, eq - 1)));
                    std::string_view rhs = trim(line.substr(eq + 1));
                    size_t colon = rhs.find(':');
                    if (colon == std::string_view::npos) throw ParseError(MDSL_ERR_SYNTAX, "Expected ':' in instrument type", ln.line_num);

                    std::string_view type_str = trim(rhs.substr(0, colon));
                    std::string_view arg_str = trim(rhs.substr(colon + 1));

                    MdslInstrumentDef def{};
                    def.id = storage->intern(id);
                    def.arg = storage->intern(arg_str);
                    def.gm_program = 0;

                    if (type_str == "gm") {
                        if (arg_str == "drum") {
                            def.type = MDSL_INST_GM_DRUM;
                        }
                        else {
                            def.type = MDSL_INST_GM;
                            def.gm_program = std::stoi(std::string(arg_str));
                        }
                    }
                    else if (type_str == "vst") {
                        def.type = MDSL_INST_VST;
                    }
                    else if (type_str == "audio" || type_str == "wav") {
                        def.type = MDSL_INST_AUDIO;
                    }
                    else {
                        throw ParseError(MDSL_ERR_SYNTAX, "Unknown instrument type: " + std::string(type_str), ln.line_num);
                    }

                    storage->instruments.push_back(def);
                    ctx.inst_map[id] = def;
                }
                else if (line.front() == '&') {
                    size_t eq = line.find('=');
                    if (eq == std::string_view::npos) throw ParseError(MDSL_ERR_SYNTAX, "Expected '=' in bus declaration", ln.line_num);
                    std::string id(trim(line.substr(1, eq - 1)));
                    std::string_view rhs = trim(line.substr(eq + 1));

                    MdslBusDef bus{};
                    bus.id = storage->intern(id);
                    bus.raw_params = storage->intern(rhs);
                    bus.norm_db = std::numeric_limits<float>::quiet_NaN();

                    for (std::string_view item : split_ws(rhs)) {
                        size_t colon = item.find(':');
                        if (colon == std::string_view::npos) {
                            throw ParseError(MDSL_ERR_SYNTAX, "Invalid bus parameter: '" + std::string(item) + "'", ln.line_num);
                        }
                        std::string_view pk = trim(item.substr(0, colon));
                        std::string_view pv = trim(item.substr(colon + 1));
                        if (pk == "bass") bus.bass_db = std::stof(std::string(pv));
                        else if (pk == "treble") bus.treble_db = std::stof(std::string(pv));
                        else if (pk == "comp") bus.comp_amount = std::stof(std::string(pv));
                        else if (pk == "reverb") bus.reverb_wet = std::stof(std::string(pv));
                        else if (pk == "norm") bus.norm_db = std::stof(std::string(pv));
                        else if (pk == "limiter") bus.limiter = (pv == "true" || pv == "TRUE" || pv == "1") ? 1 : 0;
                    }
                    storage->buses.push_back(bus);
                }
                else if (line.front() == '$' && line.find('{') != std::string_view::npos) {
                    size_t brace = line.find('{');
                    std::string scene_name(trim(line.substr(1, brace - 1)));
                    std::vector<std::string> block_lines;
                    int depth = static_cast<int>(std::count(line.begin(), line.end(), '{') - std::count(line.begin(), line.end(), '}'));

                    ++i;
                    while (i < lines.size() && depth > 0) {
                        const std::string& bl = lines[i].text;
                        depth += static_cast<int>(std::count(bl.begin(), bl.end(), '{') - std::count(bl.begin(), bl.end(), '}'));
                        if (depth > 0) block_lines.push_back(bl);
                        ++i;
                    }
                    --i;

                    ctx.scenes[scene_name] = block_lines;
                    storage->scene_line_ptrs.emplace_back();
                    for (const auto& bl : block_lines) {
                        storage->scene_line_ptrs.back().push_back(storage->intern(bl));
                    }
                    storage->scenes.push_back({
                        storage->intern(scene_name),
                        storage->scene_line_ptrs.back().data(),
                        storage->scene_line_ptrs.back().size()
                        });
                }
                else if (line.front() == '$' && line.find('=') != std::string_view::npos) {
                    size_t eq = line.find('=');
                    std::string key(trim(line.substr(1, eq - 1)));
                    std::string val(trim(line.substr(eq + 1)));
                    ctx.aliases[key] = val;
                    storage->aliases.push_back({ storage->intern(key), storage->intern(val) });
                }
                else if (line.front() == '>' || line.front() == '$') {
                    root_commands.emplace_back(line);
                    storage->root_cmd_ptrs.push_back(storage->intern(line));
                }
            }
            std::vector<PlayableTrack> playable_tracks;
            ctx.flatten_scenes(root_commands, 0.0, 0, {}, {}, playable_tracks);

            double sec_per_beat = 60.0 / ctx.bpm;
            double max_time = 0.0;
            std::map<std::pair<std::string, std::string>, int32_t> stream_lookup;
            std::set<int32_t> initialized_streams;

            auto get_or_create_stream = [&](const std::string& inst_id, const std::string& bus_id) -> int32_t {
                auto key = std::make_pair(inst_id, bus_id);
                auto it = stream_lookup.find(key);
                if (it != stream_lookup.end()) return it->second;
                int32_t idx = static_cast<int32_t>(storage->streams.size());
                storage->streams.push_back({ storage->intern(inst_id), storage->intern(bus_id) });
                stream_lookup[key] = idx;
                return idx;
                };

            for (const auto& tr : playable_tracks) {
                size_t pipe = tr.command.find('|');
                std::string_view header = trim(std::string_view(tr.command).substr(1, pipe - 1));
                std::string_view body = std::string_view(tr.command).substr(pipe + 1);

                std::string inst_id;
                std::string bus_id = "master";
                size_t arrow = header.find("->");
                if (arrow != std::string_view::npos) {
                    std::string_view left = trim(header.substr(0, arrow));
                    std::string_view right = trim(header.substr(arrow + 2));
                    if (!left.empty() && left.front() == '@') left.remove_prefix(1);
                    if (!right.empty() && right.front() == '&') right.remove_prefix(1);
                    inst_id = std::string(left);
                    bus_id = std::string(right);
                }
                else {
                    if (!header.empty() && header.front() == '@') header.remove_prefix(1);
                    inst_id = std::string(header);
                }

                auto inst_it = ctx.inst_map.find(inst_id);
                if (inst_it == ctx.inst_map.end()) {
                    throw ParseError(MDSL_ERR_UNKNOWN_SYMBOL, "Undeclared instrument '@" + inst_id + "'");
                }
                const MdslInstrumentDef& inst = inst_it->second;
                int32_t stream_idx = get_or_create_stream(inst_id, bus_id);

                if (!initialized_streams.count(stream_idx)) {
                    storage->automations.push_back({ stream_idx, MDSL_AUTO_VOL, 0.0, 0.0, 1.0f, 1.0f });
                    storage->automations.push_back({ stream_idx, MDSL_AUTO_PAN, 0.0, 0.0, 0.0f, 0.0f });
                    initialized_streams.insert(stream_idx);
                }

                auto tokens = ctx.expand_note_tokens(body, tr.transpose);
                double cursor = tr.start_beat * sec_per_beat;

                std::vector<std::unordered_map<std::string, float>> ctx_stack;
                ctx_stack.push_back({
                    {"vol", tr.overrides.count("vol") ? tr.overrides.at("vol") : 1.0f},
                    {"pan", tr.overrides.count("pan") ? tr.overrides.at("pan") : 0.0f}
                    });
                for (const auto& [p_name, p_val] : ctx_stack.back()) {
                    MdslAutoParam ap = (p_name == "pan") ? MDSL_AUTO_PAN : MDSL_AUTO_VOL;
                    storage->automations.push_back({ stream_idx, ap, cursor, cursor, p_val, p_val });
                }

                for (const auto& et : tokens) {
                    if (et.kind == ExpandedToken::PUSH_CTX) {
                        auto next_ctx = ctx_stack.back();
                        for (const auto& [k, v] : et.ctx) {
                            next_ctx[k] = v;
                            MdslAutoParam ap = (k == "pan") ? MDSL_AUTO_PAN : MDSL_AUTO_VOL;
                            storage->automations.push_back({ stream_idx, ap, cursor, cursor, v, v });
                        }
                        ctx_stack.push_back(std::move(next_ctx));
                        continue;
                    }
                    if (et.kind == ExpandedToken::POP_CTX) {
                        ctx_stack.pop_back();
                        for (const auto& [k, v] : ctx_stack.back()) {
                            MdslAutoParam ap = (k == "pan") ? MDSL_AUTO_PAN : MDSL_AUTO_VOL;
                            storage->automations.push_back({ stream_idx, ap, cursor, cursor, v, v });
                        }
                        continue;
                    }

                    std::string_view tok = et.text;
                    if (tok.front() == '[' && tok.back() == ']') {
                        std::string_view inner = tok.substr(1, tok.size() - 2);
                        size_t colon = inner.find(':');
                        if (colon == std::string_view::npos) {
                            throw ParseError(MDSL_ERR_SYNTAX, "Invalid automation tag: '" + std::string(tok) + "'");
                        }
                        std::string param(trim(inner.substr(0, colon)));
                        std::string_view val_expr = trim(inner.substr(colon + 1));
                        MdslAutoParam ap = (param == "pan") ? MDSL_AUTO_PAN : MDSL_AUTO_VOL;

                        size_t arrow_pos = val_expr.find("->");
                        if (arrow_pos != std::string_view::npos) {
                            float v_start = std::stof(std::string(trim(val_expr.substr(0, arrow_pos))));
                            std::string_view rest = val_expr.substr(arrow_pos + 2);
                            size_t c2 = rest.find(':');
                            if (c2 == std::string_view::npos) {
                                throw ParseError(MDSL_ERR_SYNTAX, "Missing duration in automation ramp: '" + std::string(tok) + "'");
                            }
                            float v_end = std::stof(std::string(trim(rest.substr(0, c2))));
                            double dur_s = std::stod(std::string(trim(rest.substr(c2 + 1)))) * sec_per_beat;
                            storage->automations.push_back({ stream_idx, ap, cursor, cursor + dur_s, v_start, v_end });
                            ctx_stack.back()[param] = v_end;
                        }
                        else {
                            float val_f = std::stof(std::string(val_expr));
                            storage->automations.push_back({ stream_idx, ap, cursor, cursor, val_f, val_f });
                            ctx_stack.back()[param] = val_f;
                        }
                        continue;
                    }

                    int vel = 95;
                    if (tok.front() != '@') {
                        size_t at = tok.rfind('@');
                        if (at != std::string_view::npos) {
                            vel = std::clamp(std::stoi(std::string(tok.substr(at + 1))), 1, 127);
                            tok = tok.substr(0, at);
                        }
                    }

                    size_t colon = tok.rfind(':');
                    if (colon == std::string_view::npos) {
                        throw ParseError(MDSL_ERR_SYNTAX, "Token missing duration: '" + std::string(tok) + "'");
                    }
                    std::string_view payload = tok.substr(0, colon);
                    std::string_view dur_str = tok.substr(colon + 1);

                    double articulation = 1.0;
                    if (!dur_str.empty() && dur_str.back() == '.') {
                        articulation = 0.4;
                        dur_str.remove_suffix(1);
                    }
                    else if (!dur_str.empty() && dur_str.back() == '~') {
                        articulation = 1.05;
                        dur_str.remove_suffix(1);
                    }

                    double dur_sec = (!dur_str.empty() && dur_str.back() == 's')
                        ? std::stod(std::string(dur_str.substr(0, dur_str.size() - 1)))
                        : std::stod(std::string(dur_str)) * sec_per_beat;

                    if (payload == "_") {
                        cursor += dur_sec;
                        continue;
                    }

                    if (inst.type == MDSL_INST_AUDIO) {
                        double offset_sec = parse_offset_seconds(payload);
                        storage->audio_slices.push_back({ stream_idx, inst.arg, offset_sec, cursor, dur_sec });
                    }
                    else {
                        bool is_drum = (inst.type == MDSL_INST_GM_DRUM);
                        for (int midi_num : parse_pitches(payload, is_drum)) {
                            storage->notes.push_back({ stream_idx, midi_num, vel, cursor, cursor + dur_sec * articulation });
                        }
                    }
                    cursor += dur_sec;
                }
                max_time = std::max(max_time, cursor);
            }

            std::sort(storage->notes.begin(), storage->notes.end(), [](const MdslNoteEvent& a, const MdslNoteEvent& b) {
                return a.start_sec < b.start_sec;
                });

            ir->total_duration_sec = max_time;
            ir->instruments = storage->instruments.data();
            ir->instrument_count = storage->instruments.size();
            ir->buses = storage->buses.data();
            ir->bus_count = storage->buses.size();
            ir->streams = storage->streams.data();
            ir->stream_count = storage->streams.size();
            ir->notes = storage->notes.data();
            ir->note_count = storage->notes.size();
            ir->automations = storage->automations.data();
            ir->automation_count = storage->automations.size();
            ir->audio_slices = storage->audio_slices.data();
            ir->audio_slice_count = storage->audio_slices.size();

            ir->aliases = storage->aliases.data();
            ir->alias_count = storage->aliases.size();
            ir->scenes = storage->scenes.data();
            ir->scene_count = storage->scenes.size();
            ir->root_commands = storage->root_cmd_ptrs.data();
            ir->root_command_count = storage->root_cmd_ptrs.size();

            ir->status = { MDSL_OK, "", -1 };
        }
        catch (const ParseError& pe) {
            storage->error_msg = pe.what();
            ir->status = { pe.code, storage->error_msg.c_str(), pe.line };
        }
        catch (const std::exception& ex) {
            storage->error_msg = ex.what();
            ir->status = { MDSL_ERR_SYNTAX, storage->error_msg.c_str(), -1 };
        }

        return ir;
    }

    MDSL_API void mdsl_free_ir(MdslSongIR* ir) {
        if (!ir) return;
        delete static_cast<IrStorage*>(ir->_internal_owner);
        delete ir;
    }
} // extern "C"