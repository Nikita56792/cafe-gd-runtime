#pragma once

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef __WIIU__
#include <nn/act/client_cpp.h>
#include <whb/log.h>
#endif

// Wii U System User Account Manager (nn::act)
// Enumerates console Mii accounts for:
//  - System user names in offline 2-player multiplayer (TV + GamePad)
//  - Selecting which console user's name and save directory are active
struct WiiUAccount {
    uint8_t slotNo = 0;         // 1..12 for real nn::act accounts, 0 for synthetic Guest
    uint32_t persistentId = 0;  // unique Wii U persistent ID (0 = guest/fallback)
    std::string name;           // UTF-8 Mii name from system
    std::string accountId;      // optional NNID
    bool isDefault = false;     // active Wii U login slot
    bool isGuest = false;
};

class WiiUAccountManager {
public:
    static WiiUAccountManager& get() {
        static WiiUAccountManager inst;
        return inst;
    }

    void init() {
        if (initialized_) return;
        initialized_ = true;
        accounts_.clear();

#ifdef __WIIU__
        const nn::Result initRes = nn::act::Initialize();
        if (initRes.IsSuccess()) {
            const nn::act::SlotNo currentSlot = nn::act::GetSlotNo();
            for (uint8_t slot = 1; slot <= 12; ++slot) {
                if (!nn::act::IsSlotOccupied(slot)) continue;
                WiiUAccount acc;
                acc.slotNo = slot;
                acc.persistentId = nn::act::GetPersistentIdEx(slot);
                acc.isDefault = (slot == currentSlot);

                int16_t miiName[nn::act::MiiNameSize] = {};
                if (nn::act::GetMiiNameEx(miiName, slot).IsSuccess()) {
                    acc.name = utf16ToUtf8(miiName, nn::act::MiiNameSize);
                }
                char nnid[nn::act::AccountIdSize] = {};
                if (nn::act::GetAccountIdEx(nnid, slot).IsSuccess() && nnid[0] != '\0') {
                    acc.accountId = nnid;
                }
                if (acc.name.empty()) {
                    acc.name = !acc.accountId.empty() ? acc.accountId
                                                      : ("Wii U User " + std::to_string(slot));
                }
                accounts_.push_back(std::move(acc));
            }
            nn::act::Finalize();
        }
        WHBLogPrintf("[Accounts] Enumerated %zu Wii U system account(s)", accounts_.size());
#endif

        finalizeAccounts();

#ifdef __WIIU__
        for (std::size_t i = 0; i < accounts_.size(); ++i) {
            WHBLogPrintf("[Accounts]  [%zu] slot=%u pid=%08X name='%s'%s",
                         i, accounts_[i].slotNo, accounts_[i].persistentId,
                         accounts_[i].name.c_str(),
                         accounts_[i].isDefault ? " (default)" : "");
        }
#endif
    }

    // Deterministic host-testable entry point for seeding arbitrary account lists.
    void initWithAccounts(std::vector<WiiUAccount> seed) {
        initialized_ = true;
        accounts_ = std::move(seed);
        hasMpCustomName_[0] = hasMpCustomName_[1] = false;
        mpCustomName_[0].clear();
        mpCustomName_[1].clear();
        finalizeAccounts();
    }

    const std::vector<WiiUAccount>& accounts() const { return accounts_; }
    int count() const { return static_cast<int>(accounts_.size()); }

    const WiiUAccount& accountAt(int idx) const {
        static const WiiUAccount fallback{0, 0x80000001u, "Player 1", "", true, false};
        if (accounts_.empty()) return fallback;
        const int clamped = ((idx % count()) + count()) % count();
        return accounts_[static_cast<std::size_t>(clamped)];
    }

    int activeSaveIndex() const { return activeSaveIndex_; }
    const WiiUAccount& activeSaveAccount() const { return accountAt(activeSaveIndex_); }
    void setActiveSaveIndex(int idx) {
        if (accounts_.empty()) return;
        activeSaveIndex_ = ((idx % count()) + count()) % count();
    }
    void cycleActiveSaveAccount(int delta = 1) { setActiveSaveIndex(activeSaveIndex_ + delta); }

    int mpPlayerIndex(int screen) const {
        return (screen == 1) ? mpPlayerIndex_[1] : mpPlayerIndex_[0];
    }
    const WiiUAccount& mpPlayerAccount(int screen) const {
        return accountAt(mpPlayerIndex(screen));
    }
    void setMpPlayerIndex(int screen, int idx) {
        if (accounts_.empty()) return;
        const int s = (screen == 1) ? 1 : 0;
        mpPlayerIndex_[s] = ((idx % count()) + count()) % count();
    }
    void cycleMpPlayerAccount(int screen, int delta = 1) {
        const int s = (screen == 1) ? 1 : 0;
        hasMpCustomName_[s] = false;
        mpCustomName_[s].clear();
        setMpPlayerIndex(s, mpPlayerIndex(s) + delta);
    }

    static constexpr int kMaxMpPlayerNameChars = 14;

    void setMpPlayerCustomName(int screen, const std::string& name) {
        const int s = (screen == 1) ? 1 : 0;
        const std::string clamped = clampUtf8Chars(name, kMaxMpPlayerNameChars);
        if (clamped.empty()) {
            hasMpCustomName_[s] = false;
            mpCustomName_[s].clear();
        } else {
            mpCustomName_[s] = clamped;
            hasMpCustomName_[s] = true;
        }
    }
    bool hasMpPlayerCustomName(int screen) const {
        return hasMpCustomName_[screen == 1 ? 1 : 0];
    }

    // Distinct positive numeric ID for MP packets / GlobalSteam (never 0, strictly
    // unique between TV and GamePad regardless of persistentId collisions or shared accounts).
    int mpPlayerUserId(int screen) const {
        auto rawIdForScreen = [&](int s) -> int {
            const auto& acc = mpPlayerAccount(s);
            const int base = static_cast<int>(acc.persistentId & 0x3FFFFFFFu);
            return (base > 0) ? base : (1001 + s);
        };
        const int id0 = rawIdForScreen(0);
        if (screen != 1) {
            return id0;
        }
        const int id1 = rawIdForScreen(1);
        if (id1 == id0) {
            return (id0 < 0x3FFFFFFF) ? (id0 + 1) : 1;
        }
        return id1;
    }

    std::string mpPlayerDisplayName(int screen) const {
        const int s = (screen == 1) ? 1 : 0;
        if (hasMpCustomName_[s] && !mpCustomName_[s].empty()) {
            return mpCustomName_[s];
        }
        const std::string suffix = (s == 0) ? " (TV)" : " (PAD)";
        const int maxBase = std::max(1, kMaxMpPlayerNameChars - static_cast<int>(suffix.size()));
        return clampUtf8Chars(mpPlayerAccount(s).name, maxBase) + suffix;
    }

    // Initial text prefilled in the rename keyboard: keeps user's custom name as-is,
    // or strips the temporary default "(TV)" / "(PAD)" hint so editing is effortless.
    std::string mpPlayerEditInitialName(int screen) const {
        const int s = (screen == 1) ? 1 : 0;
        if (hasMpCustomName_[s] && !mpCustomName_[s].empty()) {
            return mpCustomName_[s];
        }
        return clampUtf8Chars(mpPlayerAccount(s).name, kMaxMpPlayerNameChars);
    }

    // Per-user save directory: keeps legacy root directory for the default account
    // when a legacy save already exists there, and isolates secondary console users
    // under `<baseRoot>/users/<hex_pid>`.
    std::string saveDirForActiveAccount(const std::string& baseRoot) const {
        const auto& acc = activeSaveAccount();
        if (acc.isDefault || acc.persistentId == 0) {
            return baseRoot;
        }
        char hex[16];
        std::snprintf(hex, sizeof(hex), "%08x", acc.persistentId);
        return baseRoot + "/users/" + hex;
    }

    void loadSelection(const std::string& configPath) {
        std::ifstream in(configPath);
        if (!in.is_open()) return;
        std::string line;
        while (std::getline(in, line)) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = line.substr(0, eq);
            const std::string v = line.substr(eq + 1);
            const uint32_t pid = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 16));
            if (pid == 0) continue;
            for (int i = 0; i < count(); ++i) {
                if (accounts_[static_cast<std::size_t>(i)].persistentId == pid) {
                    if (k == "active_save_pid") activeSaveIndex_ = i;
                    else if (k == "mp_tv_pid") mpPlayerIndex_[0] = i;
                    else if (k == "mp_drc_pid") mpPlayerIndex_[1] = i;
                    break;
                }
            }
        }
    }

    void saveSelection(const std::string& configPath) const {
        std::ofstream out(configPath, std::ios::trunc);
        if (!out.is_open()) return;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "active_save_pid=%08x\n", activeSaveAccount().persistentId);
        out << buf;
        std::snprintf(buf, sizeof(buf), "mp_tv_pid=%08x\n", mpPlayerAccount(0).persistentId);
        out << buf;
        std::snprintf(buf, sizeof(buf), "mp_drc_pid=%08x\n", mpPlayerAccount(1).persistentId);
        out << buf;
    }

private:
    void finalizeAccounts() {
        if (accounts_.empty()) {
            WiiUAccount p1;
            p1.slotNo = 1;
            p1.persistentId = 0x80000001u;
            p1.name = "Player 1";
            p1.isDefault = true;
            accounts_.push_back(std::move(p1));
        }

        // Always ensure a distinct second selectable profile exists for 2-player local MP
        // even on consoles (or Cemu profiles) with only one system account. Pick a guest
        // persistentId that never collides with the existing account's full or masked ID.
        if (accounts_.size() == 1) {
            const uint32_t existingPid = accounts_[0].persistentId;
            uint32_t guestPid = 0x80000002u;
            if (guestPid == existingPid || (guestPid & 0x3FFFFFFFu) == (existingPid & 0x3FFFFFFFu)) {
                guestPid = 0x80000003u;
            }
            WiiUAccount guest;
            guest.slotNo = 0;
            guest.persistentId = guestPid;
            guest.name = "Guest";
            guest.isGuest = true;
            accounts_.push_back(std::move(guest));
        }

        // Default active save profile = system active Wii U account
        activeSaveIndex_ = 0;
        for (std::size_t i = 0; i < accounts_.size(); ++i) {
            if (accounts_[i].isDefault) {
                activeSaveIndex_ = static_cast<int>(i);
                break;
            }
        }
        mpPlayerIndex_[0] = activeSaveIndex_;
        mpPlayerIndex_[1] = (activeSaveIndex_ == 0 && accounts_.size() > 1) ? 1 : 0;
    }

    static std::string clampUtf8Chars(const std::string& s, int maxChars) {
        if (maxChars <= 0 || s.empty()) return {};
        std::size_t i = 0;
        int chars = 0;
        while (i < s.size() && chars < maxChars) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            std::size_t step = 1;
            if ((c & 0xE0u) == 0xC0u) step = 2;
            else if ((c & 0xF0u) == 0xE0u) step = 3;
            else if ((c & 0xF8u) == 0xF0u) step = 4;
            if (i + step > s.size()) break;
            i += step;
            ++chars;
        }
        return s.substr(0, i);
    }

    static std::string utf16ToUtf8(const int16_t* src, std::size_t maxLen) {
        std::string out;
        for (std::size_t i = 0; i < maxLen; ++i) {
            const uint16_t ch = static_cast<uint16_t>(src[i]);
            if (ch == 0) break;
            if (ch < 0x80u) {
                out.push_back(static_cast<char>(ch));
            } else if (ch < 0x800u) {
                out.push_back(static_cast<char>(0xC0u | (ch >> 6)));
                out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
            } else {
                out.push_back(static_cast<char>(0xE0u | (ch >> 12)));
                out.push_back(static_cast<char>(0x80u | ((ch >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (ch & 0x3Fu)));
            }
        }
        return out;
    }

    bool initialized_ = false;
    std::vector<WiiUAccount> accounts_;
    int activeSaveIndex_ = 0;
    int mpPlayerIndex_[2] = {0, 1};
    std::string mpCustomName_[2];
    bool hasMpCustomName_[2] = {false, false};
};
