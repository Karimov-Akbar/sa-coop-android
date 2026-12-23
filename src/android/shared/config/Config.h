#pragma once
// coop.ini of the phone, in Android/data/<package>/files/coop: what the player typed in the menu stays for the next game.
#include <cstdint>
#include <map>
#include <set>
#include <string>

namespace coop {

struct Config {
    std::string dir;  // Android/data/<package>/files/coop, with no slash at the end
    std::string host;  // empty: the field shows an example of a code (a made-up address there sent new players nowhere)
    uint16_t port = 7788;
    std::string nick = "Phone";
    std::string password;  // to join, and the phone's own server when it hosts (as the PC's F9)
    int maxPlayers = 2;     // the phone hosts: how many play, 2 to 4
    // the phone hosts: its choices for the whole game, as the PC's F9 (friendly fire, shared life, /tp, cheats)
    bool friendlyFire = false, sharedLife = false, partnerTeleport = true, partnerCheats = true;
    std::string turn;  // [server] turn: the PC server's TURN relay for friends behind any NAT (the phone hosts), empty none
    bool gps = true;  // [game] gps: the road route to the map target on the radar while driving (the PC's)
    bool jpatch = true;  // [jpatch] enabled: JPatch of the APK (the loader reads it too), from the next start
    bool skygfx = true;  // [skygfx] enabled: SkyGFX Mobile of the APK in part (features/skygfx), from the next start
    // [skygfx] filter: its colour filter, 0 the phone game's own, 1 as on the PS2, 2 as on the PC, 3 none; -1 not chosen
    // yet (the PS2's, or what SkyGFX's own ini says)
    int skygfxFilter = -1;
    // [game] partner_arrow: the other players on the radar and the map as arrows turned with their heading (the PC's)
    bool partnerArrow = true;
    bool partnerBlip = true;  // [game] partner_blip: the other players' marks on the radar and the map (the PC's)
    // [game] name_tags, over the players' heads (the PC's): 1 the name, health, weapon and stars, 2 the same with no name, 0 nothing
    enum : int { TAGS_NONE = 0, TAGS_ALL = 1, TAGS_HEALTH = 2 };
    int nameTags = TAGS_ALL;
    // [game] no_pause_menu: in a session the world runs on under the game's menu and map (the PC's)
    bool noPauseMenu = true;
    bool limiterFreed = false;  // [game] limiter_freed: the game's own limit of 30 frames was turned off once (app/patches)
    // [voice] as the PC's: enabled (the others' voices and our microphone's button), volume of the others, mic_gain of
    // ours, proximity: 0 one volume, 1 fades with distance to a floor, 2 silent past 60 m or in another interior
    bool voiceEnabled = true;
    float voiceVolume = 1.0f, micGain = 1.0f;
    int voiceProximity = 1;
    // [voice] volumes, muted (the PC's format): each other player's voice by its nickname, "Nick:70,Other:150" in percent of
    // voiceVolume (0-200, 100 for one not there), and the nicknames not heard, "Nick2,Nick3" (its volume is kept). A
    // nickname has no ':' or ',' (SanitizeNickname)
    std::map<std::string, int> voiceVolumes;
    std::set<std::string> voiceMuted;
    // [player] skin: the game's person our CJ wears (the skins window, the PC's F4), 0 CJ himself; a skin of the packs or
    // an own one is kept there as the PC keeps it, "<key>.dff" (skinFile, skin 0 then)
    int skin = 0;
    std::string skinFile;
    std::string markColour;  // [player] mark_colour: our mark on the others' radar (red, green, blue, white, yellow), empty: blue
    bool forceRelay = false;  // invite codes: skip the direct attempt (relay tests), [debug] force_relay
    // [chat] lines: how many lines the chat shows (3-20); size: its letters, 1 as made (0.5-2)
    int chatLines = 8;
    float chatSize = 1.0f;
    // [chat] keyboard: 1 the mod's own, drawn as the mobile SA-MP and CRMP clients' (chat/Keyboard), 0 the phone's (ChatBar)
    bool chatKeyboard = true;
    // [lobby] public: the phone's hosted game is in the list of open games (the launchers' and the SA:COOP window's),
    // as the PC's F9 checkbox; off by default, as there
    bool lobbyPublic = false;
    std::string lobbyLanguage;  // [lobby] language: one of lobby::kLanguages the list names the game with (empty: the mod's)
    bool cleo = true;         // [cleo] enabled: the scripts of the folder cleo (features/cleo), from the next start
    bool openFolder = false;  // [launcher] open_folder: mods and skins come out of Android_unprotected (the launcher's OpenFolder)
    // [net] last_*: the game this phone joined last, for «Вернуться к <host>» of the SA:COOP window (the PC's)
    std::string lastHost, lastJoin, lastPassword;
    uint16_t lastPort = 7788;

    void Load(const std::string& folder);
    void Save() const;
};

Config& Cfg();

}  // namespace coop
