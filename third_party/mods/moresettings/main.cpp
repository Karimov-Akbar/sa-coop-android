// SA:COOP (11.12.2026): GTA:SA More Settings by RusJJ (MIT, LICENSE here), altered for the game's version 2.11.311
// (libGame.so) of the SA:COOP APK: its places of 2.10 are found again in 2.11.311's code, which another compiler built
// (E:/GTA COOP Docs/android.md, "Моды AML для 2.10"; the port's docs/ARCHITECTURE.md). The changed lines say "SA:COOP".
#include <string>
#include <string.h> // SA:COOP: memcmp
#include <mod/amlmod.h>
#include <mod/logger.h>

#include <filesystem>
namespace fs = std::filesystem;

#define sizeofA(__aVar)  ((int)(sizeof(__aVar)/sizeof(__aVar[0])))
#include "GTASA_STRUCTS_210.h"  // SA:COOP: ours (third_party/mods/common)

MYMOD(net.rusjj.gtasa.moresettings, GTA:SA More Settings, 1.6, RusJJ)
NEEDGAME(com.rockstargames.gtasa)
BEGIN_DEPLIST()
    ADD_DEPENDENCY_VER(net.rusjj.aml, 1.2)
    ADD_DEPENDENCY_VER(net.rusjj.gtasa.utils, 1.4)
END_DEPLIST()

/* SA Utils */
#include "isautils.h"
ISAUtils* sautils = nullptr;

/* Saves */
uintptr_t pGTASA = 0;
void* hGTASA = NULL;
bool bSAMPMode = false; // Some settings are not safe for SAMP
float *m_fMouseAccelHorzntl;
CWidget** m_pWidgets;
int (*LIB_KeyboardState)(int);
bool (*TouchInterface_IsReleased)(int, CVector2D*, int);

/* Config */
int debugLvl = 0;
int debugTopleft = 0;
int fpsLimit = 60;  // SA:COOP: 2.11.311's own limit (kLimitStart); 2.10's 30 halved the frames of a player who set none
int freezeTime = 0;
int sensi = 18;
int radarMenuMode = 0;

const char* pYesNo[] = 
{
    "FEM_OFF",
    "FEM_ON",
};
const char* pFPSToggler[] = 
{
    "FEM_OFF",
    "Show as 'FPS: 60.00'",
    "Show as 'FPS: 60'",
    "Show as '60.00'",
    "Show as '60'",
};
const char* pRadarMenuToggler[] = 
{
    "FEM_ON",
    "FEM_OFF",
};

enum eSettingToChange : unsigned char
{
    DebugFPS = 0,
    DebugFPSTopLeft,
    LimitFPS,
    Sensitivity,
    FreezeTime,
    RadarMenuBehaviour,
    
    SettingsMax
};

/* SA:COOP: the places of 2.11.311 (offsets in libGame.so) */
// DisplayFPS: the counter's format ("FPS: %.2f", 10 bytes); `mov w8, #200.0f` (the y factor) at its PrintString
constexpr uintptr_t kFpsFormat = 0x24DCFF, kFpsY = 0x497A0C;
constexpr uint32_t kFpsYWord = 0x52A86908;  // what is there: movz w8, #0x4348, lsl #16
// DoGameState(float): RsGlobal.frameLimit = 60 at the start, then each frame (30 while the pad is off: left as it is)
constexpr uintptr_t kLimitStart = 0x3685B8, kLimitFrame1 = 0x368644, kLimitFrame2 = 0x368924;
constexpr uintptr_t kClockUpdate = 0x477308;  // CClock::Update
constexpr uintptr_t kEscapeSlot = 0x846940;   // the GOT slot of CPad::GetEscapeJustDown
uintptr_t pFrontEnd = 0;       // FrontEndMenuManager: +0xC1 shows the counter (Idle reads it, as 2.10)
float* pStickSens = nullptr;   // AIMWEAPON_STICK_SENS
uint32_t clockFirstWord = 0;   // CClock::Update's first instruction, put back when time runs again

char szRetText[8];
void OnSettingChange(int oldVal, int newVal, void* data)
{
    eSettingToChange set = (eSettingToChange)(intptr_t)data; // why do i need to cast it to int first? bruh compiler moment
    switch(set)
    {
        case DebugFPS:
        {
            aml->MLSSetInt("MORSDBGLVL", newVal);
            *(bool*)(pFrontEnd + 0xC1) = (newVal != 0);  // SA:COOP
            switch(newVal)
            {
                case 1:
                    strcpy((char*)(pGTASA + kFpsFormat), "FPS: %.2f");
                    break;
                case 2:
                    strcpy((char*)(pGTASA + kFpsFormat), "FPS: %.0f");
                    break;
                case 3:
                    strcpy((char*)(pGTASA + kFpsFormat), "%.2f");
                    break;
                case 4:
                    strcpy((char*)(pGTASA + kFpsFormat), "%.0f");
                    break;
            }
            break;
        }
        case DebugFPSTopLeft:
        {
            aml->MLSSetInt("MORSDBGTL", newVal);
            // SA:COOP: the y factor 200.0f of 2.11.311's DisplayFPS made 4.0f (2.10 got it from a stub)
            aml->Write32(pGTASA + kFpsY, (newVal != 0) ? sacoop_a64::Movz(8, 0x4080, 1, false) : kFpsYWord);
            break;
        }
        case LimitFPS:
        {
            aml->MLSSetInt("MORSFPS", newVal);
            // SA:COOP: 2.11.311 keeps 60 in three places of DoGameState(float), registers w9, w8, w8
            aml->Write32(pGTASA + kLimitStart, sacoop_a64::Movz(9, newVal, 0, false));
            aml->Write32(pGTASA + kLimitFrame1, sacoop_a64::Movz(8, newVal, 0, false));
            aml->Write32(pGTASA + kLimitFrame2, sacoop_a64::Movz(8, newVal, 0, false));
            break;
        }
        case FreezeTime:
        {
            aml->MLSSetInt("MORSFREZ", newVal);
            // SA:COOP: "on" (1) stops the clock, "off" puts its first instruction back: the author's 2.10 build had them
            // the other way round (on did nothing, off froze the time)
            switch(newVal)
            {
                case 0:
                    aml->Write32(pGTASA + kClockUpdate, clockFirstWord);  // SA:COOP: 2.11.311's own first instruction
                    break;

                default:
                    aml->PlaceRET(pGTASA + kClockUpdate);  // SA:COOP
                    break;
            }
            break;
        }
        case Sensitivity:
        {
            aml->MLSSetInt("MORSSENSI", newVal);
            *pStickSens = 0.001f + (float)newVal / 3000.0f;  // SA:COOP
            *m_fMouseAccelHorzntl = 0.001f + (float)newVal / 3000.0f; // for CLEO+
            break;
        }
        case RadarMenuBehaviour:
        {
            aml->MLSSetInt("MORSRDRM", newVal);
            radarMenuMode = newVal;
            break;
        }

        default: return;
    }
}
const char* OnFPSLimitDraw(int newVal, void* data)
{
    sprintf(szRetText, "%d", newVal);
    return szRetText;
}

DECL_HOOK(bool, GetEscapeJustDown, CPad* self)
{
    if(radarMenuMode == 1)
    {
        TouchInterface_IsReleased(161, NULL, 1); // does its own logic to show widget &etc
        return (LIB_KeyboardState(0) == 0);
    }
    return GetEscapeJustDown(self);
}

extern "C" void OnAllModsLoaded()
{
    logger->SetTag("GTASA More Settings (SA:COOP, 2.11.311)");
    // SA:COOP: this build is for 2.11.311 alone: its places are checked against the game's code before any is used
    pGTASA = aml->GetLib("libGame.so");
    hGTASA = aml->GetLibHandle("libGame.so");
    if(!pGTASA || !hGTASA || *(uint32_t*)(pGTASA + kFpsY) != kFpsYWord ||
       *(uint32_t*)(pGTASA + kLimitStart) != sacoop_a64::Movz(9, 60, 0, false) || memcmp((char*)(pGTASA + kFpsFormat), "FPS: %.2f", 10) != 0)
    {
        logger->Error("This build is for GTA:SA 2.11.311 of the SA:COOP APK: not this game, nothing changed");
        return;
    }
    pFrontEnd = aml->GetSym(hGTASA, "FrontEndMenuManager");
    pStickSens = (float*)aml->GetSym(hGTASA, "AIMWEAPON_STICK_SENS");
    clockFirstWord = *(uint32_t*)(pGTASA + kClockUpdate);
    if(!pFrontEnd || !pStickSens)
    {
        logger->Error("FrontEndMenuManager or AIMWEAPON_STICK_SENS not found: nothing changed");
        return;
    }

    bSAMPMode = (aml->GetLibHandle("libsamp.so") != NULL || aml->GetLibHandle("libvoice.so") != NULL ||
                 aml->GetLibHandle("libAlyn_SAMPMOBILE.so") != NULL || aml->HasMod("net.rusjj.resamp") ||
                 aml->GetLibHandle("libSAMP.so") != NULL || aml->GetLibHandle("libbass.so") != NULL);

    aml->Unprot(pGTASA + kFpsFormat, 10);  // SA:COOP: the flag and the sensitivity are in writable data here

    sautils = (ISAUtils*)GetInterface("SAUtils");
    if(sautils != NULL)
    {   
        SET_TO(m_fMouseAccelHorzntl,    aml->GetSym(hGTASA,"_ZN7CCamera20m_fMouseAccelHorzntlE"));
        SET_TO(m_pWidgets,              aml->GetSym(hGTASA, "_ZN15CTouchInterface10m_pWidgetsE")); // SA:COOP
        SET_TO(LIB_KeyboardState,       aml->GetSym(hGTASA,"_Z17LIB_KeyboardState13OSKeyboardKey"));
        SET_TO(TouchInterface_IsReleased, aml->GetSym(hGTASA,"_ZN15CTouchInterface10IsReleasedENS_9WidgetIDsEP9CVector2Di"));

        //HOOKPLT(AnyWidgetsUsingAltBack, pGTASA + BYBIT(0x6702B0, 0x840868));
        HOOKPLT(GetEscapeJustDown,      pGTASA + kEscapeSlot); // SA:COOP

        ///////

        aml->MLSGetInt("MORSDBGLVL", &debugLvl); clampint(0, 4, &debugLvl);
        if(debugLvl != 0) OnSettingChange(0, debugLvl, (void*)DebugFPS);
        sautils->AddClickableItem(SetType_Game, "Show FPS", debugLvl, 0, sizeofA(pFPSToggler)-1, pFPSToggler, OnSettingChange, (void*)DebugFPS);

        aml->MLSGetInt("MORSDBGTL", &debugTopleft); clampint(0, 1, &debugTopleft);
        if(debugTopleft) OnSettingChange(0, 1, (void*)DebugFPSTopLeft);
        sautils->AddClickableItem(SetType_Game, "FPS in TopLeft corner", debugTopleft, 0, sizeofA(pYesNo)-1, pYesNo, OnSettingChange, (void*)DebugFPSTopLeft);

        aml->MLSGetInt("MORSFPS", &fpsLimit); clampint(20, 160, &fpsLimit);
        OnSettingChange(0, fpsLimit, (void*)LimitFPS);
        sautils->AddSliderItem(SetType_Game, "FPS Limit", fpsLimit, 20, 160, OnSettingChange, OnFPSLimitDraw, (void*)LimitFPS);

        if(!bSAMPMode)
        {
            aml->MLSGetInt("MORSFREZ", &freezeTime); clampint(0, 1, &freezeTime);
            sautils->AddClickableItem(SetType_Game, "Freeze Time", freezeTime, 0, sizeofA(pYesNo)-1, pYesNo, OnSettingChange, (void*)FreezeTime);
            if(freezeTime) OnSettingChange(0, 1, (void*)FreezeTime);
        }

        aml->MLSGetInt("MORSSENSI", &sensi); clampint(0, 100, &sensi);
        sautils->AddSliderItem(SetType_Controller, "Touch Sensitivity", sensi, 0, 100, OnSettingChange, NULL, (void*)Sensitivity);
        OnSettingChange(18, sensi, (void*)Sensitivity);
        
        aml->MLSGetInt("MORSRDRM", &radarMenuMode); clampint(0, 1, &radarMenuMode);
        OnSettingChange(0, radarMenuMode, (void*)RadarMenuBehaviour);
        sautils->AddClickableItem(SetType_Game, "Radar-menu Click", radarMenuMode, 0, sizeofA(pRadarMenuToggler)-1, pRadarMenuToggler, OnSettingChange, (void*)RadarMenuBehaviour);
    }
}
