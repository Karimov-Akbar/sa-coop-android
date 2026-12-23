#include "shared/config/Config.h"

#include <algorithm>
#include <cstdlib>

#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"
#include "shared/lang/Lang.h"

namespace coop {


Config& Cfg() {
    static Config c;
    return c;
}

void Config::Load(const std::string& folder) {
    dir = folder;
    bool chatKnown = false;
    Ini ini;
    if (ini.Load(Utf8ToWide(dir + "/coop.ini"))) {
        host = ini.Get("net", "host", host);
        port = (uint16_t)ini.GetInt("net", "port", port);
        nick = SanitizeNickname(ini.Get("net", "nick", nick));
        password = ini.Get("net", "password", password);
        // the PC's key; a file made before 0.3.6.1 says only [game] english, and one with neither was Russian
        std::string language = ini.Get("player", "language", "");
        i18n::Use(i18n::FromCode(!language.empty() ? language : ini.GetBool("game", "english", false) ? "en" : "ru"));
        gps = ini.GetBool("game", "gps", gps);
        jpatch = ini.GetBool("jpatch", "enabled", jpatch);
        skygfx = ini.GetBool("skygfx", "enabled", skygfx);
        skygfxFilter = std::clamp(ini.GetInt("skygfx", "filter", skygfxFilter), -1, 3);
        partnerArrow = ini.GetBool("game", "partner_arrow", partnerArrow);
        partnerBlip = ini.GetBool("game", "partner_blip", partnerBlip);
        nameTags = ini.Get("game", "name_tags", "") == "2" ? TAGS_HEALTH : ini.GetBool("game", "name_tags", true) ? TAGS_ALL : TAGS_NONE;
        noPauseMenu = ini.GetBool("game", "no_pause_menu", noPauseMenu);
        limiterFreed = ini.GetBool("game", "limiter_freed", limiterFreed);
        voiceEnabled = ini.GetBool("voice", "enabled", voiceEnabled);
        voiceVolume = std::clamp(ini.GetFloat("voice", "volume", voiceVolume), 0.0f, 4.0f);
        micGain = std::clamp(ini.GetFloat("voice", "mic_gain", micGain), 0.0f, 8.0f);
        for (const std::string& one : Split(ini.Get("voice", "volumes", ""), ',')) {
            size_t colon = one.rfind(':');
            std::string name = colon == std::string::npos ? "" : Trim(one.substr(0, colon));
            if (!name.empty()) voiceVolumes[name] = std::clamp(atoi(one.c_str() + colon + 1), 0, 200);
        }
        for (const std::string& one : Split(ini.Get("voice", "muted", ""), ','))
            if (std::string name = Trim(one); !name.empty()) voiceMuted.insert(name);
        // a number since #155 (2: past 60 m or in another interior nobody is heard); a word as GetBool reads it is 1 or 0
        if (!ini.Get("voice", "proximity", "").empty())
            voiceProximity = ini.GetBool("voice", "proximity", false) ? 1 : std::clamp(ini.GetInt("voice", "proximity", 0), 0, 2);
        std::string s = Trim(ini.Get("player", "skin", ""));
        if (s.size() > 4 && ToLower(s.substr(s.size() - 4)) == ".dff") skinFile = ToLower(s.substr(0, s.size() - 4));
        else skin = atoi(s.c_str());
        markColour = ini.Get("player", "mark_colour", markColour);
        maxPlayers = ini.GetInt("server", "max_players", maxPlayers);
        friendlyFire = ini.GetBool("server", "friendly_fire", friendlyFire);
        sharedLife = ini.GetBool("server", "shared_life", sharedLife);
        partnerTeleport = ini.GetBool("server", "partner_teleport", partnerTeleport);
        partnerCheats = ini.GetBool("server", "partner_cheats", partnerCheats);
        turn = Trim(ini.Get("server", "turn", turn));
        forceRelay = ini.GetBool("debug", "force_relay", forceRelay);
        chatLines = ini.GetInt("chat", "lines", chatLines);
        chatSize = ini.GetFloat("chat", "size", chatSize);
        chatKeyboard = ini.GetBool("chat", "keyboard", chatKeyboard);
        lobbyPublic = ini.GetBool("lobby", "public", lobbyPublic);
        lobbyLanguage = ini.Get("lobby", "language", "");
        openFolder = ini.GetBool("launcher", "open_folder", openFolder);
        cleo = ini.GetBool("cleo", "enabled", cleo);
        lastHost = ini.Get("net", "last_host", lastHost);
        lastJoin = ini.Get("net", "last_join", lastJoin);
        lastPassword = ini.Get("net", "last_password", lastPassword);
        lastPort = (uint16_t)ini.GetInt("net", "last_port", lastPort);
        chatKnown = !ini.Get("chat", "lines", "").empty() && !ini.Get("chat", "size", "").empty() &&
                    !ini.Get("chat", "keyboard", "").empty();
    }
    chatLines = std::clamp(chatLines, 3, 20);
    chatSize = std::clamp(chatSize, 0.5f, 2.0f);
    if (maxPlayers < 2 || maxPlayers > 4) maxPlayers = 2;
    if (skin < 7 || skin > 288) skin = 0;  // the game's ordinary people only (features/skins)
    if (nick.empty()) nick = "Phone";
    if (!chatKnown) Save();  // the chat's keys in the file, for the player to find
}

void Config::Save() const {
    Ini ini;
    ini.Load(Utf8ToWide(dir + "/coop.ini"));  // keeps the player's comments and keys of later versions
    ini.Set("net", "host", host);
    ini.SetInt("net", "port", port);
    ini.Set("net", "nick", nick);
    ini.Set("net", "password", password);
    ini.Set("player", "language", i18n::Code(i18n::Current()));
    std::string volumes, muted;
    for (const auto& [name, v] : voiceVolumes) volumes += Format("%s%s:%d", volumes.empty() ? "" : ",", name.c_str(), v);
    for (const std::string& name : voiceMuted) muted += (muted.empty() ? "" : ",") + name;
    ini.Set("voice", "volumes", volumes);
    ini.Set("voice", "muted", muted);
    if (skinFile.empty()) ini.SetInt("player", "skin", skin);
    else ini.Set("player", "skin", skinFile + ".dff");
    ini.Set("player", "mark_colour", markColour);
    ini.SetInt("server", "max_players", maxPlayers);
    ini.Set("server", "friendly_fire", friendlyFire ? "1" : "0");
    ini.Set("server", "shared_life", sharedLife ? "1" : "0");
    ini.Set("server", "partner_teleport", partnerTeleport ? "1" : "0");
    ini.Set("server", "partner_cheats", partnerCheats ? "1" : "0");
    if (limiterFreed) ini.Set("game", "limiter_freed", "1");
    ini.Set("jpatch", "enabled", jpatch ? "1" : "0");
    ini.Set("skygfx", "enabled", skygfx ? "1" : "0");
    if (skygfxFilter >= 0) ini.SetInt("skygfx", "filter", skygfxFilter);
    ini.SetInt("chat", "lines", chatLines);
    ini.Set("chat", "size", Format("%.2f", chatSize));
    ini.Set("chat", "keyboard", chatKeyboard ? "1" : "0");
    ini.Set("lobby", "public", lobbyPublic ? "1" : "0");
    if (!lobbyLanguage.empty()) ini.Set("lobby", "language", lobbyLanguage);
    ini.Set("net", "last_host", lastHost);
    ini.Set("net", "last_join", lastJoin);
    ini.Set("net", "last_password", lastPassword);
    ini.SetInt("net", "last_port", lastPort);
    ini.Save(Utf8ToWide(dir + "/coop.ini"));
}

}  // namespace coop
