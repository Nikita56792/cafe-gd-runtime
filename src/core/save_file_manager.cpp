#include "save_file_manager.h"
#include "deferred_file_store.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <fstream>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <whb/log.h>

namespace {

constexpr int kSaveVersion = 1;

const std::array<const char*, 7> kSaveCandidates = {
    "/vol/save/openbr/playerdata.cfg",
    "/vol/save/common/openbr/playerdata.cfg",
    "/vol/external01/save/openbr/playerdata.cfg",
    "save/openbr/playerdata.cfg",
    "content/save/playerdata.cfg",
    "ports/wiiu/save/playerdata.cfg",
    "ports/wiiu/build/title/OpenBuckshotRoulette_WiiU/content/save/playerdata.cfg",
};

std::string trim(const std::string& in) {
    std::size_t b = 0;
    std::size_t e = in.size();
    while (b < e && std::isspace(static_cast<unsigned char>(in[b]))) b++;
    while (e > b && std::isspace(static_cast<unsigned char>(in[e - 1]))) e--;
    return in.substr(b, e - b);
}

std::string dirnameOf(const std::string& path) {
    std::size_t p = path.find_last_of("/\\");
    if (p == std::string::npos) return {};
    return path.substr(0, p);
}

bool fileExists(const std::string& path) {
    deferred_files::Snapshot cached;
    if(deferred_files::lookup(path,cached)) return bool(cached);
    std::ifstream in(path, std::ios::binary);
    return in.good();
}

bool ensureDirRecursive(const std::string& dir) {
    if (dir.empty()) return false;
    std::string normalized = dir;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');

    std::size_t pos = 0;
    if (!normalized.empty() && normalized[0] == '/') pos = 1;

    while (true) {
        pos = normalized.find('/', pos);
        std::string part = (pos == std::string::npos) ? normalized : normalized.substr(0, pos);
        if (!part.empty()) {
            if (::mkdir(part.c_str(), 0777) != 0) {
                struct stat info{};
                if (::stat(part.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) return false;
            }
        }
        if (pos == std::string::npos) break;
        pos += 1;
    }
    return true;
}

bool parseBool(const std::string& value, bool fallback) {
    std::string v = trim(value);
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    return fallback;
}

int parseInt(const std::string& value, int fallback) {
    // Non-throwing parse (the build is -fno-exceptions; std::stoi would terminate
    // on malformed input instead of throwing).
    const std::string s = trim(value);
    if (s.empty()) return fallback;
    char* end = nullptr;
    errno = 0;
    const long r = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || errno != 0) return fallback;
    return static_cast<int>(r);
}

float parseFloat(const std::string& value, float fallback) {
    const std::string s = trim(value);
    if (s.empty()) return fallback;
    char* end = nullptr;
    errno = 0;
    const float r = std::strtof(s.c_str(), &end);
    if (end == s.c_str()) return fallback;
    return r;
}

std::string serialize(const GlobalVars& vars) {
    std::ostringstream out;
    out << "version=" << kSaveVersion << "\n";
    out << "music_enabled=" << (vars.musicEnabled ? 1 : 0) << "\n";
    out << "colorblind=" << (vars.colorblind ? 1 : 0) << "\n";
    out << "using_controller=" << (vars.usingController ? 1 : 0) << "\n";
    out << "greyscale_death=" << (vars.greyscaleDeath ? 1 : 0) << "\n";
    out << "windowed=" << (vars.windowed ? 1 : 0) << "\n";
    out << "language=" << vars.language << "\n";
    out << "volume_music=" << vars.volumeMusic << "\n";
    out << "volume_sfx=" << vars.volumeSFX << "\n";

    out << "current_batch_index=" << vars.currentBatchIndex << "\n";
    out << "has_signed_waiver=" << (vars.hasSignedWaiver ? 1 : 0) << "\n";
    out << "player_name=" << vars.playerName << "\n";
    out << "has_read_introduction=" << (vars.hasReadIntroduction ? 1 : 0) << "\n";
    out << "player_entering_from_death=" << (vars.playerEnteringFromDeath ? 1 : 0) << "\n";
    out << "entering_from_true_death=" << (vars.enteringFromTrueDeath ? 1 : 0) << "\n";
    out << "cutter_dialogue_read=" << (vars.cutterDialogueRead ? 1 : 0) << "\n";

    out << "endless_mode=" << (vars.endlessMode ? 1 : 0) << "\n";
    out << "endless_score=" << vars.endlessScore << "\n";
    out << "endless_rounds_beat=" << vars.endlessRoundsBeat << "\n";
    out << "has_read_item_swap_introduction=" << vars.hasReadItemSwapIntroduction << "\n";
    out << "has_read_item_distribution_intro=" << vars.hasReadItemDistributionIntro << "\n";
    out << "has_read_item_distribution_intro_2=" << vars.hasReadItemDistributionIntro2 << "\n";
    out << "test_value=" << vars.testValue << "\n";
    out << "number_of_dialogue_read=" << vars.numberOfDialogueRead << "\n";
    out << "skipping_shell_description=" << vars.skippingShellDescription << "\n";
    out << "indicator_shown=" << vars.indicatorShown << "\n";
    out << "seen_hint=" << vars.seenHint << "\n";
    out << "seen_god=" << vars.seenGod << "\n";
    out << "stat_shotsFired=" << vars.stat_shotsFired << "\n";
    out << "stat_shellsEjected=" << vars.stat_shellsEjected << "\n";
    out << "stat_doorsKicked=" << vars.stat_doorsKicked << "\n";
    out << "stat_cigSmoked=" << vars.stat_cigSmoked << "\n";
    out << "stat_beerDrank=" << vars.stat_beerDrank << "\n";
    out << "double_or_nothing_unlocked=" << vars.doubleOrNothingUnlocked << "\n";
    out << "pills_selected=" << vars.pillsSelected << "\n";
    return out.str();
}

void appendInputBindings(std::ostringstream& out, const InputManager& input) {
    for (int i = 0; i < InputManager::kBindableActionCount; ++i) {
        const auto actionId = static_cast<BindableActionId>(i);
        const std::string actionName = InputManager::getBindableActionName(actionId);
        out << "bind_keyboard_" << actionName << "="
            << input.serializeBindingToken(actionId, BindingSlot::KEYBOARD) << "\n";
        out << "bind_controller_" << actionName << "="
            << input.serializeBindingToken(actionId, BindingSlot::CONTROLLER) << "\n";
    }
}

bool parseConfig(const std::string& path, std::map<std::string, std::string>& out) {
    const auto bytes=deferred_files::read(path);
    if(!bytes) return false;
    std::istringstream in(std::string(bytes->begin(),bytes->end()));
    if (!in.good()) return false;

    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        std::string value = trim(line.substr(eq + 1));
        if (!key.empty()) out[key] = value;
    }
    return true;
}

void applyMapToVars(const std::map<std::string, std::string>& cfg, GlobalVars& vars) {
    vars.musicEnabled = parseBool(
        cfg.count("music_enabled") ? cfg.at("music_enabled") : "1",
        vars.musicEnabled);
    vars.colorblind = parseBool(
        cfg.count("colorblind") ? cfg.at("colorblind") : "0",
        vars.colorblind);
    vars.usingController = parseBool(
        cfg.count("using_controller") ? cfg.at("using_controller") : "0",
        vars.usingController);
    vars.greyscaleDeath = parseBool(
        cfg.count("greyscale_death") ? cfg.at("greyscale_death") : "1",
        vars.greyscaleDeath);
    vars.windowed = parseBool(
        cfg.count("windowed") ? cfg.at("windowed") : "0",
        vars.windowed);
    if (cfg.count("language")) {
        vars.language = trim(cfg.at("language"));
        if (vars.language.empty()) {
            vars.language = "EN";
        }
    }

    vars.volumeMusic = std::clamp(parseFloat(
        cfg.count("volume_music") ? cfg.at("volume_music") : "1.0",
        vars.volumeMusic), 0.0f, 1.0f);
    vars.volumeSFX = std::clamp(parseFloat(
        cfg.count("volume_sfx") ? cfg.at("volume_sfx") : "1.0",
        vars.volumeSFX), 0.0f, 1.0f);

    vars.currentBatchIndex = std::max(0, parseInt(
        cfg.count("current_batch_index") ? cfg.at("current_batch_index") : "0",
        vars.currentBatchIndex));
    vars.hasSignedWaiver = parseBool(
        cfg.count("has_signed_waiver") ? cfg.at("has_signed_waiver") : "0",
        vars.hasSignedWaiver);
    if (cfg.count("player_name")) {
        vars.playerName = trim(cfg.at("player_name"));
        if (vars.playerName.empty()) {
            vars.playerName = "PLAYER";
        }
    }
    vars.hasReadIntroduction = parseBool(
        cfg.count("has_read_introduction") ? cfg.at("has_read_introduction") : "0",
        vars.hasReadIntroduction);
    vars.playerEnteringFromDeath = parseBool(
        cfg.count("player_entering_from_death") ? cfg.at("player_entering_from_death") : "0",
        vars.playerEnteringFromDeath);
    vars.enteringFromTrueDeath = parseBool(
        cfg.count("entering_from_true_death") ? cfg.at("entering_from_true_death") : "0",
        vars.enteringFromTrueDeath);
    vars.cutterDialogueRead = parseBool(
        cfg.count("cutter_dialogue_read") ? cfg.at("cutter_dialogue_read") : "0",
        vars.cutterDialogueRead);

    if (cfg.count("has_read_item_swap_introduction")) vars.hasReadItemSwapIntroduction = parseBool(cfg.at("has_read_item_swap_introduction"), vars.hasReadItemSwapIntroduction);
    if (cfg.count("has_read_item_distribution_intro")) vars.hasReadItemDistributionIntro = parseBool(cfg.at("has_read_item_distribution_intro"), vars.hasReadItemDistributionIntro);
    if (cfg.count("has_read_item_distribution_intro_2")) vars.hasReadItemDistributionIntro2 = parseBool(cfg.at("has_read_item_distribution_intro_2"), vars.hasReadItemDistributionIntro2);
    if (cfg.count("test_value")) vars.testValue = std::max(0, parseInt(cfg.at("test_value"), vars.testValue));
    if (cfg.count("number_of_dialogue_read")) vars.numberOfDialogueRead = std::max(0, parseInt(cfg.at("number_of_dialogue_read"), vars.numberOfDialogueRead));
    if (cfg.count("skipping_shell_description")) vars.skippingShellDescription = parseBool(cfg.at("skipping_shell_description"), vars.skippingShellDescription);
    if (cfg.count("indicator_shown")) vars.indicatorShown = parseBool(cfg.at("indicator_shown"), vars.indicatorShown);
    if (cfg.count("seen_hint")) vars.seenHint = parseBool(cfg.at("seen_hint"), vars.seenHint);
    if (cfg.count("seen_god")) vars.seenGod = parseBool(cfg.at("seen_god"), vars.seenGod);
    if (cfg.count("stat_shotsFired")) vars.stat_shotsFired = std::max(0, parseInt(cfg.at("stat_shotsFired"), vars.stat_shotsFired));
    if (cfg.count("stat_shellsEjected")) vars.stat_shellsEjected = std::max(0, parseInt(cfg.at("stat_shellsEjected"), vars.stat_shellsEjected));
    if (cfg.count("stat_doorsKicked")) vars.stat_doorsKicked = std::max(0, parseInt(cfg.at("stat_doorsKicked"), vars.stat_doorsKicked));
    if (cfg.count("stat_cigSmoked")) vars.stat_cigSmoked = std::max(0, parseInt(cfg.at("stat_cigSmoked"), vars.stat_cigSmoked));
    if (cfg.count("stat_beerDrank")) vars.stat_beerDrank = std::max(0, parseInt(cfg.at("stat_beerDrank"), vars.stat_beerDrank));
    if (cfg.count("double_or_nothing_unlocked")) vars.doubleOrNothingUnlocked = parseBool(cfg.at("double_or_nothing_unlocked"), vars.doubleOrNothingUnlocked);
    if (cfg.count("pills_selected")) vars.pillsSelected = std::max(0, parseInt(cfg.at("pills_selected"), vars.pillsSelected));

    vars.endlessMode = parseBool(
        cfg.count("endless_mode") ? cfg.at("endless_mode") : "0",
        vars.endlessMode);
    vars.endlessScore = std::max(0, parseInt(
        cfg.count("endless_score") ? cfg.at("endless_score") : "0",
        vars.endlessScore));
    vars.endlessRoundsBeat = std::max(0, parseInt(
        cfg.count("endless_rounds_beat") ? cfg.at("endless_rounds_beat") : "0",
        vars.endlessRoundsBeat));
}

void applyMapToInput(const std::map<std::string, std::string>& cfg, InputManager& input) {
    for (const auto& entry : cfg) {
        const std::string& key = entry.first;
        const std::string& value = entry.second;
        constexpr const char* kKeyboardPrefix = "bind_keyboard_";
        constexpr const char* kControllerPrefix = "bind_controller_";
        if (key.rfind(kKeyboardPrefix, 0) == 0) {
            input.deserializeBindingToken(key.substr(std::char_traits<char>::length(kKeyboardPrefix)),
                                          BindingSlot::KEYBOARD,
                                          value);
        } else if (key.rfind(kControllerPrefix, 0) == 0) {
            input.deserializeBindingToken(key.substr(std::char_traits<char>::length(kControllerPrefix)),
                                          BindingSlot::CONTROLLER,
                                          value);
        }
    }
}

} // namespace

bool NativeSaveFileManager::loadFromDisk(GlobalVars& vars, InputManager* input) {
    std::map<std::string, std::string> cfg;

    if (!resolvedPath_.empty() && fileExists(resolvedPath_)) {
        if (parseConfig(resolvedPath_, cfg)) {
            applyMapToVars(cfg, vars);
            if (input) {
                applyMapToInput(cfg, *input);
            }
            WHBLogPrintf("Save loaded: %s", resolvedPath_.c_str());
            return true;
        }
    }

    if (fixedPath_) return false;
    for (const char* candidate : kSaveCandidates) {
        if (!fileExists(candidate)) continue;
        if (!parseConfig(candidate, cfg)) continue;
        resolvedPath_ = candidate;
        applyMapToVars(cfg, vars);
        if (input) {
            applyMapToInput(cfg, *input);
        }
        WHBLogPrintf("Save loaded: %s", resolvedPath_.c_str());
        return true;
    }

    WHBLogPrintf("Save not found. Using defaults.");
    return false;
}

bool NativeSaveFileManager::saveToDisk(const GlobalVars& vars, const InputManager* input) {
    std::ostringstream payloadBuilder;
    payloadBuilder << serialize(vars);
    if (input) {
        appendInputBindings(payloadBuilder, *input);
    }
    const std::string payload = payloadBuilder.str();
    if(fixedPath_ && !resolvedPath_.empty())
        return deferred_files::write(resolvedPath_,payload.data(),payload.size());

    std::array<std::string, 8> targets = {
        resolvedPath_,
        std::string(kSaveCandidates[0]),
        std::string(kSaveCandidates[1]),
        std::string(kSaveCandidates[2]),
        std::string(kSaveCandidates[3]),
        std::string(kSaveCandidates[4]),
        std::string(kSaveCandidates[5]),
        std::string(kSaveCandidates[6]),
    };

    for (const std::string& target : targets) {
        if (fixedPath_ && target != resolvedPath_) continue;
        if (target.empty()) continue;
        const std::string dir = dirnameOf(target);
        if (!dir.empty() && !ensureDirRecursive(dir)) continue;

        std::ofstream out(target, std::ios::trunc);
        if (!out.is_open()) continue;
        out << payload;
        out.close();
        if (!out.fail()) {
            resolvedPath_ = target;
            WHBLogPrintf("Save written: %s", resolvedPath_.c_str());
            return true;
        }
    }

    WHBLogPrintf("Save write failed on all candidate paths");
    return false;
}

bool NativeSaveFileManager::clearSave() {
    if(fixedPath_ && !resolvedPath_.empty()) return deferred_files::remove(resolvedPath_);
    bool removedAny = false;
    std::array<std::string, 8> targets = {
        resolvedPath_,
        std::string(kSaveCandidates[0]),
        std::string(kSaveCandidates[1]),
        std::string(kSaveCandidates[2]),
        std::string(kSaveCandidates[3]),
        std::string(kSaveCandidates[4]),
        std::string(kSaveCandidates[5]),
        std::string(kSaveCandidates[6]),
    };

    for (const std::string& target : targets) {
        if (fixedPath_ && target != resolvedPath_) continue;
        if (target.empty() || !fileExists(target)) {
            continue;
        }
        if (std::remove(target.c_str()) == 0) {
            removedAny = true;
            WHBLogPrintf("Save cleared: %s", target.c_str());
            if (!fixedPath_ && target == resolvedPath_) {
                resolvedPath_.clear();
            }
        }
    }

    return removedAny;
}
