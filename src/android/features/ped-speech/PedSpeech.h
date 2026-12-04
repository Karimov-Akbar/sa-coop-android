#pragma once
// What people say outside missions and cutscenes (the PC's features/ped-speech, G_PED_SPEECH): a passer-by's remark, two
// peds chatting, a cop's shout, a scream when shots ring out, CJ's own lines. A ped picks a line of its voice at random,
// and only within 40 m of its game's camera, so each game had its own lines and the other's copies stayed silent. The
// game of the ped's owner reports the line its ped starts (CAEPedSpeechAudioEntity::LoadAndPlaySpeech: its bank and
// sound), and the other game plays that very line on its copy of the ped or of the player; the copies say nothing of
// their own. Our person near another player but far from our camera speaks as if our camera were that player's. A police
// helicopter's or boat's loudspeaker (CAEPedlessSpeechAudioEntity) talks in its game's police AI only: its line's context
// goes, and the other game says one of that context from its copy. The phone's audio banks are the PC's (BankLkup.dat,
// PakFiles.dat, BankSlot.dat of the APK match the PC's byte for byte, 23.11.2026), so a bank and a sound are the same line.
// Game thread.

namespace coop::pedspeech {

void Install();

}  // namespace coop::pedspeech
