#pragma once

#include <cstdlib>
#include <cstring>
#include <string>

#ifdef __WIIU__
#include <coreinit/filesystem.h>
#include <coreinit/mcp.h>
#include <coreinit/userconfig.h>
#include <malloc.h>
#include <nn/swkbd/swkbd_cpp.h>
#include <padscore/kpad.h>
#include <vpad/input.h>
#include <whb/log.h>
#endif

// Wii U System Software Keyboard (nn::swkbd) wrapper for full Unicode (UTF-16 <-> UTF-8)
// text entry on TV + GamePad. Work memory is allocated only while the keyboard is open
// and freed immediately when closed, keeping MEM2 untouched during gameplay.
class WiiUSwkbd {
public:
    ~WiiUSwkbd() { shutdown(); }

    bool isActive() const { return active_; }
    int targetSlot() const { return targetSlot_; }

    static constexpr int kMaxPlayerNameChars = 14;

    bool open(int slot,
              const std::string& initialUtf8,
              const std::string& hintUtf8,
              int maxLength = kMaxPlayerNameChars,
              const std::string& appLocale = "") {
#ifdef __WIIU__
        if (active_) return false;
        shutdown();

        FSInit();
        std::memset(&fsClient_, 0, sizeof(fsClient_));
        FSAddClient(&fsClient_, FS_ERROR_FLAG_NONE);
        fsAdded_ = true;

        const uint32_t workSize = nn::swkbd::GetWorkMemorySize(0);
        workMem_ = memalign(0x40, workSize);
        if (!workMem_) {
            WHBLogPrintf("[SWKBD] failed to allocate %u bytes work memory", workSize);
            shutdown();
            return false;
        }
        std::memset(workMem_, 0, workSize);

        nn::swkbd::RegionType region = detectConsoleRegion();
        nn::swkbd::LanguageType lang = detectConsoleLanguage(region, appLocale);

        nn::swkbd::CreateArg createArg{};
        createArg.regionType = region;
        createArg.workMemory = workMem_;
        createArg.fsClient = &fsClient_;
        if (!nn::swkbd::Create(createArg)) {
            WHBLogPrintf("[SWKBD] nn::swkbd::Create failed (region=%d)", static_cast<int>(region));
            shutdown();
            return false;
        }
        created_ = true;

        initialUtf16_ = utf8ToUtf16(initialUtf8);
        hintUtf16_ = utf8ToUtf16(hintUtf8);

        nn::swkbd::AppearArg appearArg{};
        appearArg.keyboardArg.configArg.languageType = lang;
        appearArg.keyboardArg.configArg.controllerType = nn::swkbd::ControllerType::DrcGamepad;
        appearArg.keyboardArg.configArg.keyboardMode = nn::swkbd::KeyboardMode::Full;
        appearArg.keyboardArg.configArg.accessFlags = 0x7FFFF;
        appearArg.keyboardArg.configArg.keyboardLayout = nn::swkbd::KeyboardLayout::LanguageDefault;
        appearArg.keyboardArg.configArg.showWordSuggestions = false;
        appearArg.keyboardArg.configArg.disableNewLine = true;
        appearArg.keyboardArg.configArg.drawSysWiiPointer = true;

        appearArg.inputFormArg.type = nn::swkbd::InputFormType::Default;
        appearArg.inputFormArg.initialText = initialUtf16_.c_str();
        appearArg.inputFormArg.hintText = hintUtf16_.c_str();
        appearArg.inputFormArg.maxTextLength = maxLength;
        appearArg.inputFormArg.passwordMode = nn::swkbd::PasswordMode::Clear;
        appearArg.inputFormArg.higlightInitialText = false;
        appearArg.inputFormArg.showCopyPasteButtons = false;

        if (!nn::swkbd::AppearInputForm(appearArg)) {
            WHBLogPrintf("[SWKBD] nn::swkbd::AppearInputForm failed");
            shutdown();
            return false;
        }
        nn::swkbd::SetCursorPos(static_cast<int>(initialUtf16_.size()));
        nn::swkbd::SetEnableOkButton(hasVisibleChar(initialUtf16_.c_str()));

        active_ = true;
        closing_ = false;
        confirmed_ = false;
        hasLastVpad_ = false;
        std::memset(&lastVpad_, 0, sizeof(lastVpad_));
        activeController_ = nn::swkbd::ControllerType::DrcGamepad;
        targetSlot_ = slot;
        resultUtf8_.clear();
        WHBLogPrintf("[SWKBD] opened slot=%d region=%d lang=%d initial='%s'",
                     slot, static_cast<int>(region), static_cast<int>(lang), initialUtf8.c_str());
        return true;
#else
        (void)slot; (void)initialUtf8; (void)hintUtf8; (void)maxLength; (void)appLocale;
        return false;
#endif
    }

    // Pump input and keyboard state. Returns true on the single frame the keyboard
    // finishes closing with OK confirmed, writing the UTF-8 result into outName.
    bool update(std::string& outName, int& outSlot) {
#ifdef __WIIU__
        if (!active_) return false;

        // Read all buffered 60 Hz VPAD samples (up to 16) so 30 FPS frames never drop
        // short button triggers, and calibrate GamePad touch points via
        // VPADGetTPCalibratedPoint() as required by nn::swkbd::Calc().
        VPADStatus vpadBuf[16]{};
        VPADReadError vpadErr = VPAD_READ_NO_SAMPLES;
        const int32_t vpadRead = VPADRead(VPAD_CHAN_0, vpadBuf, 16, &vpadErr);
        VPADStatus vpad{};
        bool hasVpad = false;
        if (vpadRead > 0 && vpadErr == VPAD_READ_SUCCESS) {
            vpad = vpadBuf[0];
            uint32_t trig = 0;
            uint32_t rel = 0;
            for (int32_t i = 0; i < vpadRead; ++i) {
                trig |= vpadBuf[i].trigger;
                rel |= vpadBuf[i].release;
            }
            vpad.trigger = trig;
            vpad.release = rel;
            auto calibrateTouch = [](VPADTouchData& tp) {
                if (tp.touched) {
                    VPADTouchData calibrated{};
                    VPADGetTPCalibratedPoint(VPAD_CHAN_0, &calibrated, &tp);
                    tp = calibrated;
                }
            };
            calibrateTouch(vpad.tpNormal);
            calibrateTouch(vpad.tpFiltered1);
            calibrateTouch(vpad.tpFiltered2);
            lastVpad_ = vpad;
            lastVpad_.trigger = 0;
            lastVpad_.release = 0;
            hasLastVpad_ = true;
            hasVpad = true;
        } else if (hasLastVpad_) {
            vpad = lastVpad_;
            hasVpad = true;
        }

        KPADStatus kpad[4]{};
        bool hasKpad[4] = {false, false, false, false};
        for (int ch = 0; ch < 4; ++ch) {
            KPADStatus kbuf[16]{};
            KPADError kerr = KPAD_ERROR_NO_SAMPLES;
            const int32_t kread = KPADReadEx(static_cast<KPADChan>(ch), kbuf, 16, &kerr);
            if (kread > 0 && kerr == KPAD_ERROR_OK) {
                kpad[ch] = kbuf[0];
                uint32_t trig = 0, rel = 0;
                uint32_t cTrig = 0, cRel = 0;
                uint32_t pTrig = 0, pRel = 0;
                for (int32_t i = 0; i < kread; ++i) {
                    trig |= kbuf[i].trigger;
                    rel |= kbuf[i].release;
                    if (kbuf[i].extensionType == WPAD_EXT_CLASSIC || kbuf[i].extensionType == WPAD_EXT_MPLUS_CLASSIC) {
                        cTrig |= kbuf[i].classic.trigger;
                        cRel |= kbuf[i].classic.release;
                    } else if (kbuf[i].extensionType == WPAD_EXT_PRO_CONTROLLER) {
                        pTrig |= kbuf[i].pro.trigger;
                        pRel |= kbuf[i].pro.release;
                    }
                }
                kpad[ch].trigger = trig;
                kpad[ch].release = rel;
                if (kpad[ch].extensionType == WPAD_EXT_CLASSIC || kpad[ch].extensionType == WPAD_EXT_MPLUS_CLASSIC) {
                    kpad[ch].classic.trigger = cTrig;
                    kpad[ch].classic.release = cRel;
                } else if (kpad[ch].extensionType == WPAD_EXT_PRO_CONTROLLER) {
                    kpad[ch].pro.trigger = pTrig;
                    kpad[ch].pro.release = pRel;
                }
                hasKpad[ch] = true;
            }
        }

        // Switch swkbd active controller focus automatically when the user presses
        // buttons on GamePad vs Wii Remote / Pro / Classic Controller.
        if (hasVpad && (vpad.trigger != 0 || vpad.tpNormal.touched != 0)) {
            if (activeController_ != nn::swkbd::ControllerType::DrcGamepad) {
                activeController_ = nn::swkbd::ControllerType::DrcGamepad;
                nn::swkbd::SetControllerRemo(activeController_);
            }
        } else {
            for (int ch = 0; ch < 4; ++ch) {
                if (!hasKpad[ch]) continue;
                const bool kActive = (kpad[ch].trigger != 0)
                    || ((kpad[ch].extensionType == WPAD_EXT_PRO_CONTROLLER) && kpad[ch].pro.trigger != 0)
                    || ((kpad[ch].extensionType == WPAD_EXT_CLASSIC || kpad[ch].extensionType == WPAD_EXT_MPLUS_CLASSIC) && kpad[ch].classic.trigger != 0);
                if (kActive) {
                    const auto targetCtrl = static_cast<nn::swkbd::ControllerType>(ch);
                    if (activeController_ != targetCtrl) {
                        activeController_ = targetCtrl;
                        nn::swkbd::SetControllerRemo(activeController_);
                    }
                    break;
                }
            }
        }

        // Snapshot whether the input box was already empty before Calc(), so pressing B
        // on an empty field (or MINUS at any time) cleanly exits swkbd from a controller.
        const char16_t* preCalcStr = nn::swkbd::GetInputFormString();
        const bool wasEmptyBeforeCalc = (!preCalcStr || preCalcStr[0] == 0);
        bool manualCancelRequested = false;
        if (!closing_ && nn::swkbd::GetStateInputForm() == nn::swkbd::State::Visible) {
            const bool vpadMinus = hasVpad && ((vpad.trigger & VPAD_BUTTON_MINUS) != 0);
            const bool vpadBEmpty = hasVpad && wasEmptyBeforeCalc && ((vpad.trigger & VPAD_BUTTON_B) != 0);
            bool kpadCancel = false;
            for (int ch = 0; ch < 4; ++ch) {
                if (!hasKpad[ch]) continue;
                if (kpad[ch].extensionType == WPAD_EXT_PRO_CONTROLLER) {
                    if ((kpad[ch].pro.trigger & WPAD_PRO_BUTTON_MINUS) != 0 ||
                        (wasEmptyBeforeCalc && (kpad[ch].pro.trigger & WPAD_PRO_BUTTON_B) != 0)) {
                        kpadCancel = true;
                    }
                } else if (kpad[ch].extensionType == WPAD_EXT_CLASSIC || kpad[ch].extensionType == WPAD_EXT_MPLUS_CLASSIC) {
                    if ((kpad[ch].classic.trigger & WPAD_CLASSIC_BUTTON_MINUS) != 0 ||
                        (wasEmptyBeforeCalc && (kpad[ch].classic.trigger & WPAD_CLASSIC_BUTTON_B) != 0)) {
                        kpadCancel = true;
                    }
                } else {
                    if ((kpad[ch].trigger & WPAD_BUTTON_MINUS) != 0 ||
                        (wasEmptyBeforeCalc && (kpad[ch].trigger & WPAD_BUTTON_B) != 0)) {
                        kpadCancel = true;
                    }
                }
            }
            manualCancelRequested = vpadMinus || vpadBEmpty || kpadCancel;
        }

        nn::swkbd::ControllerInfo ci{};
        ci.vpad = hasVpad ? &vpad : nullptr;
        for (int ch = 0; ch < 4; ++ch) {
            ci.kpad[ch] = hasKpad[ch] ? &kpad[ch] : nullptr;
        }

        nn::swkbd::Calc(ci);
        if (nn::swkbd::IsNeedCalcSubThreadFont()) {
            nn::swkbd::CalcSubThreadFont();
        }
        if (nn::swkbd::IsNeedCalcSubThreadPredict()) {
            nn::swkbd::CalcSubThreadPredict();
        }

        if (!closing_) {
            const char16_t* cur = nn::swkbd::GetInputFormString();
            nn::swkbd::SetEnableOkButton(hasVisibleChar(cur));

            if (nn::swkbd::IsDecideOkButton(nullptr)) {
                resultUtf8_ = trimControlChars(utf16ToUtf8(cur));
                confirmed_ = !resultUtf8_.empty();
                nn::swkbd::DisappearInputForm();
                closing_ = true;
            } else if (nn::swkbd::IsDecideCancelButton(nullptr) || manualCancelRequested) {
                confirmed_ = false;
                nn::swkbd::DisappearInputForm();
                closing_ = true;
            }
        }

        if (closing_ && nn::swkbd::GetStateInputForm() == nn::swkbd::State::Hidden) {
            const bool ok = confirmed_;
            const int slot = targetSlot_;
            std::string finalName = resultUtf8_;
            shutdown();
            if (ok) {
                outName = std::move(finalName);
                outSlot = slot;
                WHBLogPrintf("[SWKBD] confirmed slot=%d name='%s'", outSlot, outName.c_str());
                return true;
            }
            WHBLogPrintf("[SWKBD] cancelled slot=%d", slot);
        }
        return false;
#else
        (void)outName; (void)outSlot;
        return false;
#endif
    }

    void drawTV() const {
#ifdef __WIIU__
        if (active_ && created_) {
            nn::swkbd::DrawTV();
        }
#endif
    }

    void drawDRC() const {
#ifdef __WIIU__
        if (active_ && created_) {
            nn::swkbd::DrawDRC();
        }
#endif
    }

    void shutdown() {
#ifdef __WIIU__
        if (created_) {
            if (nn::swkbd::GetStateInputForm() != nn::swkbd::State::Hidden) {
                nn::swkbd::DisappearInputForm();
            }
            nn::swkbd::Destroy();
            created_ = false;
        }
        if (fsAdded_) {
            FSDelClient(&fsClient_, FS_ERROR_FLAG_NONE);
            fsAdded_ = false;
        }
        if (workMem_) {
            std::free(workMem_);
            workMem_ = nullptr;
        }
#endif
        active_ = false;
        closing_ = false;
        confirmed_ = false;
        targetSlot_ = -1;
        resultUtf8_.clear();
        initialUtf16_.clear();
        hintUtf16_.clear();
    }

    static std::u16string utf8ToUtf16(const std::string& s) {
        std::u16string out;
        std::size_t i = 0;
        while (i < s.size()) {
            uint32_t cp = 0;
            const uint8_t b0 = static_cast<uint8_t>(s[i]);
            if (b0 < 0x80u) {
                cp = b0;
                i += 1;
            } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < s.size()) {
                cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
                i += 2;
            } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < s.size()) {
                cp = ((b0 & 0x0Fu) << 12)
                   | ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6)
                   | (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
                i += 3;
            } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < s.size()) {
                cp = ((b0 & 0x07u) << 18)
                   | ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 12)
                   | ((static_cast<uint8_t>(s[i + 2]) & 0x3Fu) << 6)
                   | (static_cast<uint8_t>(s[i + 3]) & 0x3Fu);
                i += 4;
            } else {
                i += 1;
                continue;
            }
            if (cp <= 0xFFFFu) {
                out.push_back(static_cast<char16_t>(cp));
            } else if (cp <= 0x10FFFFu) {
                cp -= 0x10000u;
                out.push_back(static_cast<char16_t>(0xD800u | (cp >> 10)));
                out.push_back(static_cast<char16_t>(0xDC00u | (cp & 0x3FFu)));
            }
        }
        return out;
    }

    static std::string utf16ToUtf8(const char16_t* src) {
        std::string out;
        if (!src) return out;
        for (std::size_t i = 0; src[i] != 0; ++i) {
            uint32_t cp = static_cast<uint16_t>(src[i]);
            if (cp >= 0xD800u && cp <= 0xDBFFu && src[i + 1] != 0) {
                const uint32_t lo = static_cast<uint16_t>(src[i + 1]);
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    ++i;
                }
            }
            if (cp < 0x80u) {
                out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800u) {
                out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            } else if (cp < 0x10000u) {
                out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            } else {
                out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
            }
        }
        return out;
    }

private:
    static bool hasVisibleChar(const char16_t* src) {
        if (!src) return false;
        for (std::size_t i = 0; src[i] != 0; ++i) {
            const uint16_t ch = static_cast<uint16_t>(src[i]);
            if (ch > 0x20u && ch != 0x3000u) return true;
        }
        return false;
    }

    static std::string trimControlChars(std::string s) {
        std::string out;
        out.reserve(s.size());
        for (unsigned char c : s) {
            if (c == '\r' || c == '\n' || c == '\t') continue;
            out.push_back(static_cast<char>(c));
        }
        while (!out.empty() && out.front() == ' ') out.erase(out.begin());
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

#ifdef __WIIU__
    static nn::swkbd::RegionType detectConsoleRegion() {
        const int32_t mcp = MCP_Open();
        if (mcp >= 0) {
            MCPSysProdSettings settings{};
            const MCPError err = MCP_GetSysProdSettings(mcp, &settings);
            MCP_Close(mcp);
            if (err == 0) {
                switch (settings.product_area) {
                    case MCP_REGION_JAPAN:  return nn::swkbd::RegionType::Japan;
                    case MCP_REGION_USA:    return nn::swkbd::RegionType::USA;
                    case MCP_REGION_EUROPE: return nn::swkbd::RegionType::Europe;
                    case MCP_REGION_CHINA:  return nn::swkbd::RegionType::China;
                    case MCP_REGION_KOREA:  return nn::swkbd::RegionType::Korea;
                    case MCP_REGION_TAIWAN: return nn::swkbd::RegionType::Taiwan;
                    default: break;
                }
            }
        }
        return nn::swkbd::RegionType::Europe;
    }

    static nn::swkbd::LanguageType detectConsoleLanguage(nn::swkbd::RegionType region,
                                                         const std::string& appLocale) {
        // Honour Russian when console region is Europe (supports EN/RU/FR/DE/IT/ES/NL/PT)
        if (region == nn::swkbd::RegionType::Europe) {
            if (appLocale == "RU" || appLocale == "UA") return nn::swkbd::LanguageType::Russian;
            if (appLocale == "DE") return nn::swkbd::LanguageType::German;
            if (appLocale == "FR") return nn::swkbd::LanguageType::French;
            if (appLocale == "IT") return nn::swkbd::LanguageType::Italian;
            if (appLocale == "ES" || appLocale == "ES LATAM") return nn::swkbd::LanguageType::Spanish;
            if (appLocale == "PT" || appLocale == "BR") return nn::swkbd::LanguageType::Portuguese;
        } else if (region == nn::swkbd::RegionType::USA) {
            if (appLocale == "FR") return nn::swkbd::LanguageType::French;
            if (appLocale == "ES" || appLocale == "ES LATAM") return nn::swkbd::LanguageType::Spanish;
            if (appLocale == "PT" || appLocale == "BR") return nn::swkbd::LanguageType::Portuguese;
        } else if (region == nn::swkbd::RegionType::Japan) {
            return nn::swkbd::LanguageType::Japanese;
        } else if (region == nn::swkbd::RegionType::China) {
            return nn::swkbd::LanguageType::SimplifiedChinese;
        } else if (region == nn::swkbd::RegionType::Korea) {
            return nn::swkbd::LanguageType::Korean;
        } else if (region == nn::swkbd::RegionType::Taiwan) {
            return nn::swkbd::LanguageType::TraditionalChinese;
        }

        // Fall back to system menu language from userconfig ("cafe.language")
        const UCHandle uc = UCOpen();
        if (uc >= 0) {
            uint32_t sysLang = 1;
            UCSysConfig cfg{};
            std::strncpy(cfg.name, "cafe.language", sizeof(cfg.name) - 1);
            cfg.access = 0x777;
            cfg.dataType = UC_DATATYPE_UNSIGNED_INT;
            cfg.dataSize = sizeof(sysLang);
            cfg.data = &sysLang;
            const UCError err = UCReadSysConfig(uc, 1, &cfg);
            UCClose(uc);
            if (err == UC_ERROR_OK) {
                switch (sysLang) {
                    case 0:  if (region == nn::swkbd::RegionType::Japan)  return nn::swkbd::LanguageType::Japanese; break;
                    case 1:  return nn::swkbd::LanguageType::English;
                    case 2:  if (region == nn::swkbd::RegionType::USA || region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::French; break;
                    case 3:  if (region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::German; break;
                    case 4:  if (region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::Italian; break;
                    case 5:  if (region == nn::swkbd::RegionType::USA || region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::Spanish; break;
                    case 6:  if (region == nn::swkbd::RegionType::China)  return nn::swkbd::LanguageType::SimplifiedChinese; break;
                    case 7:  if (region == nn::swkbd::RegionType::Korea)  return nn::swkbd::LanguageType::Korean; break;
                    case 8:  if (region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::Dutch; break;
                    case 9:  if (region == nn::swkbd::RegionType::USA || region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::Portuguese; break;
                    case 10: if (region == nn::swkbd::RegionType::Europe) return nn::swkbd::LanguageType::Russian; break;
                    case 11: if (region == nn::swkbd::RegionType::Taiwan) return nn::swkbd::LanguageType::TraditionalChinese; break;
                    default: break;
                }
            }
        }
        return nn::swkbd::LanguageType::English;
    }

    FSClient fsClient_{};
    bool fsAdded_ = false;
    void* workMem_ = nullptr;
    bool created_ = false;
    VPADStatus lastVpad_{};
    bool hasLastVpad_ = false;
    nn::swkbd::ControllerType activeController_ = nn::swkbd::ControllerType::DrcGamepad;
#endif

    bool active_ = false;
    bool closing_ = false;
    bool confirmed_ = false;
    int targetSlot_ = -1;
    std::string resultUtf8_;
    std::u16string initialUtf16_;
    std::u16string hintUtf16_;
};
