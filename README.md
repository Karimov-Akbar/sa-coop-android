<p align="center">
  <img src="docs/images/logo.png" alt="SA:COOP Android" width="440">
</p>

<p align="center">
  <a href="https://github.com/Karimov-Akbar/sa-coop-android/releases/latest"><img src="https://img.shields.io/github/v/release/Karimov-Akbar/sa-coop-android" alt="Release"></a>
  <a href="https://github.com/Karimov-Akbar/sa-coop-android/releases"><img src="https://img.shields.io/github/downloads/Karimov-Akbar/sa-coop-android/total" alt="Downloads"></a>
  <a href="https://github.com/Karimov-Akbar/sa-coop-android/actions/workflows/build.yml"><img src="https://img.shields.io/github/actions/workflow/status/Karimov-Akbar/sa-coop-android/build.yml?branch=main" alt="Build"></a>
  <img src="https://img.shields.io/badge/GTA_San_Andreas-Android_2.11.311-orange" alt="GTA San Andreas for Android 2.11.311">
  <img src="https://img.shields.io/badge/Android-9%2B%2C_arm64-3DDC84?logo=android&logoColor=white" alt="Android 9 or newer, arm64">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
  <a href="https://t.me/cavalier_mods"><img src="https://img.shields.io/badge/News-Telegram-26A5E4?logo=telegram&logoColor=white" alt="News on Telegram"></a>
  <a href="https://dalink.to/itscavalier"><img src="https://img.shields.io/badge/Support_the_project-DonationAlerts-F57507" alt="Support the project"></a>
  <a href="https://github.com/sponsors/Karimov-Akbar"><img src="https://img.shields.io/badge/GitHub-Sponsors-EA4AAA?logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>
</p>

<p align="center"><b>English</b> · <a href="README.ru.md">Русский</a></p>

SA:COOP for Android is the port of [SA:COOP](https://github.com/Karimov-Akbar/sa-coop) to GTA San Andreas for Android.
Phones and computers go through the story together over the network: two, three or four players, phones and PCs in
any mix. One player is the host: the game runs on their save, and they start the missions. The host can be a phone
or a PC. The others connect to them and play in the same world as characters of their own, with their own money,
skills and look.

The mod's website: [karimov-akbar.github.io/sa-coop-landing](https://karimov-akbar.github.io/sa-coop-landing/).

![The same moment on the host's PC and on a partner's phone: the players walk to Big Smoke's car on Grove Street](docs/images/hero.jpg)

## What the mod does

### Phones and computers together

A phone joins a PC host with the same invite code a PC uses, and a PC joins a phone host the same way. Both versions
speak one network protocol. A phone player sees the PC players, their cars, the people around them and the host's
missions just as a PC partner does, and the PC players see the phone player the same way. Aiming and shooting, fist
fights, swimming and diving, falling off a bike together, the radio in a shared car and the crates of a mission all
pass both ways.

The two games run different story scripts: the phone's has 16 more missions and numbers its variables differently,
so a save of one does not load in the other. A partner gets the host's story progress as the values of the host's
save, translated from one script to the other, and gets its own back when the game ends. A PC partner of a phone
host plays in its own world with the host's story in it.

Phones can also play together without internet: one phone turns on its hotspot and hosts, the others join its Wi-Fi.

<p align="center"><img src="docs/images/together.gif" alt="Big Smoke's mission on the host's PC and on the phone at the same moment: the host and the phone player run side by side after a gang member"></p>

### The story together

The host starts a mission, but it only begins once all players stand in the marker. The host sees whom it waits for
and can start at once with "Start the mission now" in the SA:COOP window: the players who are away are brought over.
If a partner reaches the marker first, the host is asked whether to go there. The partners see the same texts,
subtitles, radar blips, markers, race checkpoints and timers, hear the lines characters say in missions and get the
weapons the mission gives CJ. Every player gets the mission reward. Enemies attack everyone, and any player can hurt
them. A partner killed during a mission comes back next to the host. If the host reaches a mission's objective while
a partner is still on the way, the mission waits for the partner up to 45 seconds, and "Do not wait at the
objective" ends the wait.

The partner takes part in the missions themselves: plants the charges in "Dam and Blast" and the bug in "Amphibious
Assault", throws crates off the train in "Catalyst", carries the crates in the house robbery with Ryder and plays
next to the host in the lowrider contest and the beach dance. If the host gets into a vehicle with no seat left, the
partner gets one of the same kind. In story missions the partner gets a plane, a helicopter or a jetpack of their own,
in Zero's missions an RC toy of their own, and when the host is a gunner on a helicopter or a car, the partner shoots
beside them from the other side.

<p align="center">
  <img src="docs/images/chase.gif" width="49%" alt="The Big Smoke mission on the phone: the phone player chases a gang member together with the host and the other partner">
  <img src="docs/images/race.gif" width="49%" alt="Cesar's race on the phone: the partner races in a lowrider, and the host's place shows at the top">
</p>

### Cutscenes

Cutscenes play for all players at the same time, and the partner walks next to CJ along the paths worked out for the
PC version: the phone's cutscene files are the same as the PC's. During drives the partner rides in the car with CJ
if there is a seat. A host in a skin plays CJ in it for everyone. A cutscene is skipped only when everyone agrees.

<p align="center"><img src="docs/images/cutscenes.gif" alt="A cutscene with Big Smoke on the host's PC with Russian subtitles and on the partner's phone with English subtitles: CJ, Smoke and the partners in green stand by the door"></p>

### A shared world

All players have the same pedestrians, people inside buildings, cars and police, the same time of day and the same
weather. When one player drives away, the pedestrians and cars near another player move over to that player's game
instead of vanishing. Knocked-down lamp posts and signs, broken glass and crates, fire, gang territories, the doors a
mission opens and the doors of Pay 'n' Spray and mod shops look the same for everyone. Bodies and wrecks thrown by
explosions lie in the same places for everyone. Pool balls, shooting range targets and other activity objects are
seen by the other players.

### Cars

Each player drives on their own or rides as a passenger with another: the passenger button appears next to a car.
On planes without passenger seats and on boats and helicopters with no seat left, the aboard button takes you aboard
with the driver. A passenger shoots from the window, the RPG and the heat-seeking launcher too. A tap on a window
button starts shooting at whoever is on that side, and another tap stops it. A tap on a person or a car shoots at them,
and a tap anywhere else aims there. While CJ shoots, the sight follows your finger. The driver changes the station, and everyone in the car hears the same song from the same point.
Tuning, damage, hydraulics, landing gear, turrets, trailers, the horn and the police helicopter's searchlight are
seen by the other players. A car left in a safe house garage stays in the host's world, and any player can take it
out.

<p align="center"><img src="docs/images/drive.gif" alt="The host drives Big Smoke's car on the PC, and the phone player rides in it and aims from the window"></p>

### Your own progress

Food and the gym, weapon skills, clothes, haircuts, tattoos and money are separate for each player. Driving,
motorbike, cycling and flying skills are shared: everyone has the best of the players' skills. A side job or
challenge completed by one player counts for everyone, reward included, and the export list at the docks is shared.
The friend comes into the host's world as their own CJ, in the clothes and with the tattoos their CJ has in their own
game.

### Friendly fire

Before creating the game, the host can allow friendly fire with the "Friendly fire" checkbox in the SA:COOP window.
Then the players can hurt and kill each other with bullets, fists, explosions, fire and cars. Without it they cannot
harm each other. With the "Shared life" checkbox any player's death fails the host's story mission. Without it, a
host who dies gets up next to the nearest partner a couple of seconds later and the mission goes on.

### Eleven languages

The launcher, the SA:COOP window and the hints come in English, Russian, Brazilian Portuguese, Spanish, Chinese,
Indonesian, Polish, German, Ukrainian, Turkish and French. The mod starts in the phone's language. Change it in the
launcher's settings or with the arrows at the top of the SA:COOP window. Each player picks their own.

<p align="center"><img src="docs/images/languages.jpg" alt="The SA:COOP window on the phone with the language at the top, over the game on Grove Street"></p>

### Animations

"Animations" in the SA:COOP window holds the same animations as the PC version: emotions, poses, actions and dances
from the game, animations for two and the packs of other authors, which come inside the APK. The chosen animation
shows at once on a copy of your CJ, which a finger turns, and "Play" starts it on your character for everyone.
Smoking, drinking, eating, the phone and the camera put the thing in CJ's hand.

<p align="center"><img src="docs/images/animations.gif" alt="The phone player picks Handshake in the animations window, the host's PC shows the offer, and both shake hands on Grove Street"></p>

### Skins

"Skins" in the SA:COOP window holds the game's ordinary people in tabs, the PC version's skin packs of other authors
(they come inside the APK) and your own skins. Your own skin goes into
`Android/data/com.rockstargames.gtasa/files/coop/skins` as a .dff and a .txd file of one name. If your phone does not
open that folder, turn on the [mods folder](#mods-folder). Another player sees it if they have the same files. A skin walks its person's walk and speaks with their voice. In cutscenes and story
dialogue the hero in a skin has a voice of their own, female or male by the skin, and CJ's name is heard neither in
speech nor in subtitles. These voices come inside the APK too.

<p align="center"><img src="docs/images/skins.gif" alt="The Skins window on the phone: previews of the game's people by tabs, then CJ in the chosen Families skin in his house"></p>

### Side jobs and activities together

Side jobs, races, schools, the shooting range, trucking and the quarry are played by each player in their own game.
Within 20 seconds of a side job's start the invite button on the right calls the other players in, and the trophy
button challenges them to a contest. Whoever accepts an invitation sees its markers, checkpoints and timers, can ride
along and help, and gets the same money at its end. Pool for two works with a phone on either side of the table.

<p align="center"><img src="docs/images/pool.gif" alt="One game of pool on the PC and on the phone: the phone player breaks, and the balls roll the same way on both screens"></p>

### Cheats and the showroom

Typed cheat codes do not work in this build of the game, so the SA:COOP window has "Cheats": every cheat of the game
by sections, each by a tap. Cheats for the weather, traffic and pedestrians work for everyone, and the host can
forbid cheats to everyone, the host too. The "All vehicles" tab is a full-screen showroom: every vehicle of the game by kind, a
turning model on a studio floor, a strip of pictures, the model's colours, its mass and top speed. "Put down" puts the
vehicle in front of you in the chosen colour.

The map of the pause menu has a "Teleport to the marker" button: put a marker and tap it. A driver goes with the vehicle.
It is a cheat too, so it does not work while the host forbids cheats.

<p align="center">
  <img src="docs/images/showroom.gif" width="49%" alt="The showroom on the phone: cars on a studio floor, the colours, the strip of pictures and the car's data">
  <img src="docs/images/cheats.gif" width="49%" alt="The cheats window on the phone: its tabs, and cheats turned on with a tap">
</p>

### SkyGFX

The APK carries SkyGFX Mobile by RusJJ, which was made for the game's version 2.10. The mod fits part of it to
2.11.311: the colour filter, the weather, the post effects, reflections, coronas, the sun and its glare, the aiming
markers and the water's colour. Its vehicle and building pipelines, moon, headlights and mirror do not run here.
"SkyGFX: on / off" at the bottom of the SA:COOP window in the main menu turns it on and off from the next start. If the
game crashes while SkyGFX starts, the next start goes without it.

"Colours" beside it chooses the colour filter: as on the PS2 (what you start with), as on the PC, as in the phone's game,
or none. It changes at once. While you play offline the button is in the game as well, at the bottom of the SA:COOP
window. Both settings are in the launcher too, under "Picture".

<p align="center"><img src="docs/images/skygfx.jpg" alt="CJ at sunset in Los Santos with SkyGFX on, police cars behind him"></p>

### JPatch

The mod comes with JPatch 1.11 by RusJJ, a set of fixes for the game itself, and it is on from the start. It was made for the
game's version 2.10, and nearly all of it works on 2.11.311: the cars' speed at a high frame rate, the reflections, CJ's shadow,
the sound at 44100 Hz and more. The settings that get in the way of playing together are off. You can change
any of them in `Android/data/com.rockstargames.gtasa/configs/net.rusjj.jpatch.ini`.

The switch is in the launcher: "Settings", "Picture", "JPatch". If the game crashes in JPatch, the next start goes without it.
Your own copy of JPatch in `mods` is taken before the one of the APK.

### Frames a second

The game's own settings have a "Frame Limiter" that holds 30 frames, and it is on from the factory. The mod turns it off once, and
the game no longer turns it on by itself. If your phone gets hot, turn it on again in the game's settings: the mod leaves it then.

### Textures as on the PC

In some places the phone version shows the wrong picture: white patches instead of the Sandking's stickers, cranes and
barrels full of holes, bridges without their trusses. The port shows the PC version's picture there.

### Other AML mods

AML mods made for the game's version 2.10 (64-bit) start here too. Put the mod's 64-bit file (its name often ends in
64) into `Android/data/com.rockstargames.gtasa/mods`. The `mods` folder appears after the game's first start. The
game's functions and variables such a mod names come from 2.11.311, so a mod that only hooks them works. Changes a mod
makes inside the game's code were made for 2.10. They are carried over for HeliFix, RealSkybox, PedFuncs, OnlineRadio,
RealTrafficFix, MovingMoon, IVPickups and ExGangWars, and left out for other mods. Such a mod works in part, and a message
at the start names it. A setting of a mod that cannot go in whole stays off. What each mod got is written to `coop.log`. 32-bit mods do not run.

If the game crashed at its start because of such a mod, the mod is off at the next start: its file gets the ending
`.off`, and a message names it. Remove that ending to try again. A mod that comes with files for the `files` folder,
such as the SanLTD Russian translation, needs them too.

Three popular mods are fitted to this version in full and come inside the APK: SAUtils, GPS and MoreSettings. If
your `mods` folder has one of them made for 2.10, the game puts the fitted one in its place at the start, and your
file stays there with the ending `.2.10.bak`. Players without these mods get nothing new. With GPS installed, GPS
draws the way to your map target and your mission, and SA:COOP draws only the other routes. Their sources and
licences are in `third_party/mods`.

### CLEO scripts

CLEO for Android has no 64-bit version, so the mod runs the scripts itself: those made for the phone's CLEO, for CLEOMod
and for CLEO+. This is a first try: save your game before it.

1. Put the .csa, .csi and .fxt files into `Android/data/com.rockstargames.gtasa/cleo`. If your phone does not open that
   folder, turn on the [mods folder](#mods-folder).
2. Scripts .csa start by themselves once the world has loaded. Scripts .csi are started from a list. Swipe down the middle
   of the screen to open it, or tap "CLEO" at the bottom of the SA:COOP window.

A script the game crashed with is off at the next start: its file gets the ending `.off`. Scripts that change the code of
the 32-bit game or ask for its addresses do nothing here. When a script stops, a line on the screen names it and says why. Another player sees a car
made by a script once somebody sits in it. Only the host starts missions, by a script too. Turn the scripts off in the
launcher: "Settings", "Game", "CLEO scripts".

### Mods folder

Since Android 11 file managers do not open `Android/data`. So AML mods and skins can go into the folder
`Android_unprotected` in the phone's memory:

1. In the launcher open "Settings", "Game" and tap "Mods folder". The phone opens its own settings: allow the access to
   all files and go back.
2. The phone's memory gets the folder `Android_unprotected/data/com.rockstargames.gtasa`. Everything lies in it as in
   `Android/data`: mods in `mods`, their settings in `configs`, their files in `files`, scripts in `cleo`, skins in
   `files/coop/skins`.
3. Put your files there and start the game from the launcher. It copies them into the game.

A mod you take out of this folder leaves the game too. What was in `Android/data` before stays. If both folders have a
file of one name, the game takes the one from `Android_unprotected`. The launcher does not take saves and `coop.ini` from
it. Without the access everything works as before.

### Graphics mods

You can add PC Assets, other textures, models and sounds in the launcher. The mods themselves are not in the APK. Everyone
downloads their own.

1. Download a mod and unpack it on the phone.
2. In the launcher open "Settings", "Picture", "Graphics mods" and tap "Add".
3. Choose the folder where `texdb`, `models`, `data` or `audio` are. The launcher copies it to the game and turns the mod
   on. You can delete the download then.

Several mods can be on at once. If two mods change the same things, the one higher in the list works. The launcher tells
you which one to turn off. You can remove a mod there too. Only you see and hear the mods.

If the game does not start with a new mod, open SA:COOP again. The launcher turns that mod off and tells you. This happens
with mods made for older versions of the game. The launcher does not add a broken archive of models: download such a mod
again.

With a cable and a PC you can also put a mod there yourself, into
`Android/data/com.rockstargames.gtasa/files/graphics/<the mod's name>`. If a mod's folders are right in `files`, they work
too. In the list they are "Files folder".

- A file is replaced whole. The cars and the weapons are inside `texdb/gta3.img`, so a mod of `.dff` and `.txd` files
  alone does not go in by itself: it takes the whole `gta3.img` with them inside.
- The game's script (`data/script`) is not taken from mods: SA:COOP is built on it.
- A set of textures (`texdb/gta3` and the others) is taken whole. It needs its `.txt` list and the `.dat` and `.tmb`
  files for your phone's video chip: `dxt` for Adreno (every Snapdragon), `etc` for Mali, `pvr` for PowerVR. Without them
  the game's textures stay. Files with the word `rename` in place of the format, as in PC Assets, suit every phone. There
  is no need to rename them.
- If a mod replaced the files with speech, the skins' voices are not heard in the same places.
- Files from `data` are best changed for every player alike: the cars, the weapons and the map depend on them.
- If the game crashes with a mod later, turn it off in the launcher. What was replaced is listed in `sacoop-loader.log`,
  and that file goes into "Collect logs" too.

### The launcher

SA:COOP opens with its own launcher, before the game. In it you start the game, host a game or join a friend, see the
open games, change the settings (the graphics mods and the SkyGFX colours too), read every update of the mod and collect
the logs for a bug report. It installs new versions of the mod by itself, without a new APK. The small APK's launcher
also downloads the game, about 2.8 GB, and goes on from the same place after a break.

<p align="center">
  <img src="docs/images/launcher.jpg" width="49%" alt="The launcher's main screen on the phone: what is new in the latest version, the mod's state and Start the game">
  <img src="docs/images/launcher-download.jpg" width="49%" alt="The launcher downloads the game: 1.6 of 2.8 GB, the file check and the download that goes on after a break">
</p>

### Everything else

A tap on the chat lines opens the chat with the mod's own keyboard, as on mobile SA-MP servers. The round microphone
button is the voice chat, and the farther away the partner is, the quieter they sound. A waypoint one player sets on
the map shows up on the other players' radar, and a house one player buys appears for everyone. Above the partner's
head you see their nickname, health, armour, weapon and wanted stars. The players list in the SA:COOP window shows
everyone's money and has buttons to give money and weapons and for /tp and /tphere. The speaker button by a nickname
changes that player's voice volume or mutes them, for you alone. While you play online, the game's pause menu does not
stop the world.

## Installation

You need a 64-bit phone (arm64-v8a) with Android 9 or newer. An older SA:COOP updates over, and the saves stay.

The small way: download `SA-COOP-Android-Launcher-<version>.apk` (about 65 MB) from the same release and install it. The
launcher downloads the game by itself, about 2.8 GB, and goes on from the same place after a break. It needs about 3.5 GB
of free space. Steps 2 to 4 below are the same for it.

The whole game in one file:

1. Download `SA-COOP-Android-<version>.zip` from the [latest release](https://github.com/Karimov-Akbar/sa-coop-android/releases/latest) and unpack it with
   the phone's file manager or ZArchiver. Inside is one APK: GTA San Andreas for Android 2.11.311 with SA:COOP, the
   skin packs, the animation packs, the skin voices and SkyGFX. The archive is about 2 GB and the APK about 3 GB: about
   5 GB of free space is needed. An unpacking error ("Data error", "Checksum error") means the archive was damaged
   while it downloaded. The archive in the release is whole. Delete the downloaded file and download it again in
   another browser, without a VPN or a download accelerator. If that does not help, download the archive on a
   computer, unpack it with 7-Zip and copy the APK to the phone by cable.
2. If the game is already installed, copy your saves, the `GTASAsf*.b` files from
   `Android/data/com.rockstargames.gtasa/files`. The APK is signed with another key and does not install over the
   game, and removing the game removes that folder.
3. Remove the game, install the APK and put the saves back.
4. Open SA:COOP. The launcher comes first, and it starts the game. The SA:COOP tile in the main menu opens the mod's window, and in the game it is the SA:COOP button
   at the top. Enter your nickname.

<p align="center"><img src="docs/images/menu.jpg" alt="The game's main menu on the phone with the SA:COOP tile"></p>

A newer SA:COOP APK installs over the old one, and the saves and settings stay. All players need the same version,
on phones and on PCs: different versions of the mod do not connect to each other. To make the APK from your own copy
of the game, see "Building from source".

## How to play

The host opens the SA:COOP window, the "Host a game" tab, picks a save, "New game" or "Current game", chooses how many
will play (2, 3 or 4) and taps "Start the server". A few seconds later the window shows the invite code: "Copy" puts
it on the clipboard. The code contains the host's external IP address, so only send it to the people you play with.
Under the code the host sees the "In the same network" address and, with the hotspot on, the "Hotspot" address.

The friend opens the "Join a game" tab, pastes the code ("Paste") or types the host's address and taps "Connect". The
friend's game loads their latest manual save (slots 1-8), without one the "Resume" save and without that a new game,
and the host's world comes into it.

To play without internet, the host turns on the hotspot in the phone's settings and creates the game. The others
join its Wi-Fi, clear the address field and tap "Find a game nearby". If the phone asks whether to stay on a network
without internet, answer yes.

Android stops a game that is minimized or whose screen goes off, and the server drops such a player after 15-20
seconds.

## Buttons and settings

| Button | What it does |
|---|---|
| SA:COOP at the top / the SA:COOP tile in the main menu | the SA:COOP window: the game, the players, skins, animations, cheats |
| a tap on the chat lines | the chat |
| round microphone | the voice chat |
| passenger button next to a car | get in as a passenger |
| window buttons of a passenger with a gun | a tap shoots from that window, another tap stops; held, it shoots while held |
| a tap on a person, a car or a place, as a passenger with a gun | shoot there from the window |
| aboard button | aboard a plane, boat or helicopter with no seat left |
| off button | get off, leave a turret or an RC toy |
| action, put down and throw buttons | what the mission asks: plant the bug, put down a crate, throw a package |
| invite and trophy buttons | call the others into your side job or challenge them to a contest |
| Yes / No box | answer a question: /tp, an invitation, a challenge, skipping a cutscene |
| "Start the mission now" in the window | the host starts the mission at once, the players who are away are brought over |

<p align="center"><img src="docs/images/players.jpg" alt="The SA:COOP window on the phone: three players with their money and ping and the buttons for weapons, money, /tp and /tphere"></p>

The chat supports `/coop` (the SA:COOP window), `/disconnect`, `/anims` (with a number it plays that animation at
once) and `/blip` (the colour of your mark for the others: white, red, green, blue, yellow, RRGGBB or default).

The settings are in `Android/data/com.rockstargames.gtasa/files/coop/coop.ini`. `[chat] keyboard = 0` brings back the
phone's own keyboard, `lines` and `size` change the chat. `[voice] proximity = 2` makes a partner farther than 60 m or
in another interior not heard at all. In `[game]`, `partner_blip = 0` hides the partner's radar mark, `name_tags = 0`
what is over their head (`2` leaves only the health), `gps = 0` the road route on the radar, and `no_pause_menu = 0` lets the pause menu stop the
world again. `[jpatch] enabled = 0` turns JPatch off, `[skygfx] enabled = 0` turns SkyGFX off and `filter` chooses its colours: 0 as in the phone's game, 1 as on
the PS2, 2 as on the PC, 3 none. `[files] replace = 0` turns off the game files
put right into `files`.

## Limitations

- Only GTA San Andreas for Android 2.11.311, 64-bit, is supported. AML mods made for 2.10 work as far as their
  changes fit this version (see "Other AML mods"). Mods for 2.00 are 32-bit and do not start.
- The phone and PC versions of the game have different story scripts, and their saves do not load in each other.
- Small differences of the two games' own rules stay: on the phone fists and melee weapons reach a little farther,
  the minigun fires faster, and planes and helicopters are steadier.
- Story missions and Cesar's races run in the host's game: a mission does not begin without the host in the marker.
- Pool and contests are for two. The others meanwhile do something of their own or watch.
- The host keeps the partner's profile under the partner's nickname. With a different nickname, money and skills
  start over.
- The Ammu-Nation clerk, the shooting range's shooters, the casino dealers and other people that shop and activity
  scripts place are made by each game for its own player. Different players may see them looking different.
- If no way to the host opens directly (both behind a "symmetric" NAT, common with mobile internet, or a network that
  keeps the host's packets out), the game goes through ZeroTier's servers by itself: ZeroTier is built into the mod,
  there is nothing to install. A host of version 0.3.5 has no ZeroTier inside. Then only a relay helps: a phone host
  turns it on with the `turn` line in `[server]` of `coop.ini`.

## Bugs and ideas

Report bugs, crashes and ideas in the [issues](https://github.com/Karimov-Akbar/sa-coop-android/issues/new/choose)
or in the [Telegram group](https://t.me/sacoop_forum). In the Telegram group, say that you play on a phone.

Attach the phone's logs from `Android/data/com.rockstargames.gtasa/files`: `coop/coop.log`, `coop/coop.old.log`,
`coop/coop.old2.log` and `coop/coop.old3.log` (the phone keeps the last four runs), `sacoop-loader.log` and
`aml_crashlog.txt`, which appears after a crash. After a crash, start the game once more and get to the main menu:
then the new `coop.log` says where the game fell. If a PC played too, attach its `coop\coop.log`, and if you cannot
connect, the host's `coop\server-data\server.log`.

## Building from source

You need Windows, Python 3.10 or newer and the Android NDK r27 (27.3.13750724), in `ANDROID_NDK` or in
`E:/Android/Sdk/ndk`. The skin packs, the animation packs and the skin voices come from the `package/coop` folder of
the [PC repository](https://github.com/Karimov-Akbar/sa-coop). `libAML.so` is AML 1.5.0 built from
[AndroidModLoader](https://github.com/RusJJ/AndroidModLoader).

```
python tools/build.py          # build/release/bin: libcoop.so (the mod) and libSACOOP_loader.so (the loader)
python tools/fsd_check.py      # checks the dependencies between the layers
python tools/voices_mp3.py <PC repo>/package/coop/voices <voices> <ffmpeg.exe>    # the skin voices in the phone's format
python tools/android_patch.py GAME.apk OUT.apk --key KEY.json --aml libAML.so --mod build/release/bin/libcoop.so --skinpacks <PC repo>/package/coop/skinpacks --animpacks <PC repo>/package/coop/packs --voices <voices> --skygfx libSkyGFXMobile64.so --jpatch <folder with libJPatch64.so and its LICENSE>
```

The patcher checks that the APK's `libGame.so` is the one of 2.11.311 and changes one dependency name in it (19
bytes): nothing else of the game's code changes. The key file is made on first use. Keep it: a phone installs an
update of the game only when it is signed with the same key. Next to each library the build leaves a copy with
symbols (`*.so.dbg`) for reading crash addresses.

GitHub Actions builds the mod on every push. A version tag also makes the APK of the release
(`.github/workflows/build.yml`).

## Project layout

The sources follow Feature-Sliced Design, as in the PC version. The mod has the layers `app`, `pages`, `features`,
`entities` and `shared`. The network protocol and the code shared with the PC version are a copy of the PC's
`src/common`, and they must stay the same byte for byte.

```
src/
├── android/          libcoop.so, the AML mod that runs inside the game
│   ├── app/          entry point, the frame and the touches, game patches
│   ├── pages/        the SA:COOP window, skins, animations, cheats and the showroom
│   ├── features/     story and cutscenes, the host's world, side jobs, voice, SkyGFX and more
│   ├── entities/     player, ped, vehicle, skin
│   └── shared/       engine wrappers, network, drawing and touch, config, Android platform
├── android-loader/   libSACOOP_loader.so, starts AML once the game has started
├── server/           the server a phone host runs inside the mod
└── common/           protocol, network, log and utilities shared with the PC version
tools/                build, APK patcher and signer, generators of the lists taken from the PC version
```

A layer only includes the layers below it and its own slice, which `tools/fsd_check.py` checks. How the port works
inside and why it is built this way is described in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) (in Russian).

## Third-party code

- [ENet](http://enet.bespin.org) (MIT license): network transport, `third_party/enet`.
- The core of [ZeroTier One](https://github.com/zerotier/ZeroTierOne) 1.16.2 (Mozilla Public License 2.0): the way to
  the host through ZeroTier's servers, `third_party/zerotier`. The APK carries its license in `assets/coop/licenses`.
- The commands of CLEO scripts follow the sources of [CLEOMod](https://github.com/AndroidModLoader/GTA_CLEOMod),
  [CLEO+](https://github.com/AndroidModLoader/GTASA_CLEOPlus) by Junior_Djjr and RusJJ, and RusJJ's CLEO add-ons
  IntOperations, MathOperations and IniFiles (MIT licenses, `third_party/cleo`).
- [AML, AndroidModLoader](https://github.com/RusJJ/AndroidModLoader) by RusJJ (MIT license): the mod loader the
  patcher puts into the APK, its headers in `third_party/aml`.
- SkyGFX Mobile by RusJJ (beta 0.4): the patcher puts it into the APK as it is, and the mod fits part of it to
  2.11.311.
- [JPatch](https://github.com/AndroidModLoader/JPatch) 1.11 by RusJJ: the patcher puts it into the APK as it is, with the author's
  permission. The APK carries its license in `assets/coop/licenses`. The file is not in this repository.
- The animation packs and the skin packs are the PC version's (`package/coop/packs`, `package/coop/skinpacks`), from
  other authors' mods, only the new animations and models of each:
  Salute by KOT33 ([LibertyCity](https://libertycity.net/files/gta-san-andreas/94399-salute.html)), the GTA V greeting by Alexander (Skone Modding)
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/98406-military-greeting-mod-gta-v-to-sa.html)), rap by Aleksey_Move
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/79275-animation-rapping.html)), poses by Androsz and mrandres5555
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/132610-new-static-animations.html)), poses on the ground by Ruslan Konorov
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/132637-static-animations.html)), idle actions from GTA LCS converted by Mystertv and Junior_Djjr
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/140391-new-idle-animations-from-gta-lcs.html)), disco dances by GRAF MC
  ([1](https://libertycity.net/files/gta-san-andreas/119882-anim-dance.html), [2](https://libertycity.net/files/gta-san-andreas/127294-anim-dance-v2.html)), party dances by ATField02_GR
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/242533-new-dance-animations.html)), breakdance and tricks by Arch
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/26294-new-moves-breakdance-somersaults-and-more.html)), acrobatics by Spirit
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/34680-acrostreet-and-tricking-mod-v1.html)), parkour by Paul_Cortez
  ([MTA wiki](https://wiki.multitheftauto.com/wiki/EngineLoadIFP)); with their authors' permission the Families,
  Ballas, Vagos and Aztecas gangs by CemeteryBlunts with assets by Endochronic, Cleon77, INNOCENT KILLAZ, Flaqko, Vados,
  Qube, Thiago555aug and Junior_Djjr ([1](https://libertycity.net/files/gta-san-andreas/207900-hq-families-pack-rosa-quality.html),
  [2](https://libertycity.net/files/gta-san-andreas/206135-hq-ballas-pack-rosa-quality.html), [3](https://libertycity.net/files/gta-san-andreas/203021-hq-vagos-pack-rosa-quality.html),
  [4](https://libertycity.net/files/gta-san-andreas/210958-hq-aztecas-pack-rosa-quality.html)), pedestrians cut from the game by
  Jéssica Natália, Junior_Djjr and falsenail ([LibertyCity](https://libertycity.net/files/gta-san-andreas/179162-restored-unused-peds-unoffical-update.html)),
  beta pedestrians by Camel, Shiro_Mori, Babayka, Felo23, lk_1997_kl, Pobeda1945X2, Artur$MD, Cleoude and badboy_zay put together by Elmos
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/231970-beta-peds-restored.html)), the San Fierro Rifa, Da Nang Boys,
  Triads, Italian and Russian Mafia and Angels of Death MC gangs of wizvich's pack with assets by CemeteryBlunts, SlingShot753,
  TylerNixon, DannyMODS, OgGato, DanXVII, MinnieMan121249, Persh, Stacks, Exocemetry, Jeansowaty and Thiago555aug
  ([LibertyCity](https://libertycity.net/files/gta-san-andreas/240761-criminal-peds-vary.html)).
- Structures and functions of the game were checked against aml-psdk,
  [gta-reversed](https://github.com/gta-reversed/gta-reversed) and the game's own code.

## License

The SA:COOP code is released under the MIT license (see [LICENSE](LICENSE)). ENet, AML and ZeroTier have their own
licenses. SkyGFX Mobile and JPatch belong to their author.

SA:COOP is not affiliated with Rockstar Games or Take-Two Interactive. You need your own copy of GTA San Andreas for
Android, and the repository contains no game files.
