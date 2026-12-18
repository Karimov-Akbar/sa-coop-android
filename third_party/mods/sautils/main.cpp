#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>

#include <dlfcn.h>
#include <sautils.h>
#include <sautils_2_10.h>

/* Same name but can be used for VC too! */
MYMOD(net.rusjj.gtasa.utils, SAUtils, 1.6, RusJJ)

uintptr_t pGameLib = 0;
void* pGameHandle = NULL;
bool Sacoop211Fits(uintptr_t lib);

// SA:COOP: this build is for GTA:SA 2.11.311 (libGame.so, 64-bit). Its structures are 2.10's, so it says GTASA_2_10.
extern "C" void OnModPreLoad() // PreLoad is a place for interfaces registering
{
    logger->SetTag("SAUtils64");
    pGameLib = aml->GetLib("libGame.so");
    pGameHandle = aml->GetLibHandle("libGame.so");
    if(!pGameLib || !pGameHandle || !Sacoop211Fits(pGameLib))
    {
        ((SAUtils*)sautils)->m_eLoadedGame = Unknown;
        logger->Error("Cannot determine the working game or this one is not supported!");
        return;
    }
    ((SAUtils*)sautils)->m_eLoadedGame = GTASA_2_10;
    ((SAUtils*)sautils)->InitializeSAUtils();

    ((SAUtils*)sautils)->m_pHasFLA = aml->GetLib("libplugin_fastman92limitAdjuster.so");
    RegisterInterface("SAUtils", sautils);
}
