# Skyrim Together
#### codename "TiltedEvolution"
[![GitHub release](https://img.shields.io/github/v/release/tiltedphoques/TiltedEvolution?color=23314E)](https://github.com/tiltedphoques/TiltedEvolution/releases)
[![Nexus Mods](https://img.shields.io/badge/Nexus%20Mods-download-FB923C?logo=nexusmods&logoColor=white)](https://www.nexusmods.com/skyrimspecialedition/mods/69993)
[![Language](https://img.shields.io/github/languages/top/tiltedphoques/TiltedEvolution?logo=cplusplus&color=F34B7D&logoColor=white)](https://github.com/tiltedphoques/TiltedEvolution)
[![Build status](https://github.com/tiltedphoques/TiltedEvolution/actions/workflows/windows.yml/badge.svg)](https://github.com/tiltedphoques/TiltedEvolution/actions/workflows/windows.yml)
[![Build linux](https://github.com/tiltedphoques/TiltedEvolution/actions/workflows/linux.yml/badge.svg)](https://github.com/tiltedphoques/TiltedEvolution/actions/workflows/linux.yml)
[![Discord](https://img.shields.io/discord/247835175860305931.svg?label=&logo=discord&logoColor=ffffff&color=7389D8&labelColor=6A7EC2)](https://discord.gg/skyrimtogether)

<img src="https://avatars.githubusercontent.com/u/52131158?s=200&v=4" align="right"
     alt="Size Limit logo by Anton Lovchikov" width="110" height="100">

TiltedEvolution is a framework created to enable multiplayer in Bethesda games, currently supporting **Skyrim Special Edition**.

## v1.8.7-19 playtest
This build (tag `v1.8.7-19`, from the `API-playtest` branch) is a community playtest build of this fork. It is not an official Skyrim Together release. The first section below lists the changes compared to `v1.8.7-18`. The changes in -18 and -17 and the features and fixes from earlier playtests follow after it. Please report anything that misbehaves, ideally with two or more players and the client and server logs. The server and every client need the same full version: the server list only offers *Join* on an exact match.

### Changes since v1.8.7-18
#### Doors, locks and levers
- A door or lever a player uses now reaches every player. Players in another cell see the change once they enter that cell. Load doors, doors wired to traps and most levers are left out (upstream #969).
- Locking or unlocking a door now also reaches players in other cells, who used to keep seeing the old lock state (upstream #966).

#### Crash fixes
- Remote updates (AI packages, spell casts, interrupted casts and weapon state) for an actor that is no longer loaded on your game are skipped. These used to crash the game (upstream #967).
- A spell effect that two of the game's threads remove at the same moment is now only deleted once. This crashed the game on a job thread, for example right after a sneak power attack kill with Precision.

### Changes in v1.8.7-18
#### NPCs, encounters and quests
- **Duplicated world encounters**: when every player's game spawns the same random encounter (runtime NPCs such as bandits, dragons or the Black Book's wanderers), the server now hands later players the NPC it already has instead of creating another one. Players who leave and come back are matched to the same NPC again. `Gameplay:bAdoptMatchingRuntimeNpcs` (default `true`) turns this off.
- A player who is behind in the main quest no longer brings back objectives of Dragon Rising or The Way of the Voice for players who are further along, for example near Riverwood. Only the main quest and run-once quests are guarded, and only for stages a player already reached, so repeatable guild and DLC quests start over as before.
- The server log has `[SpawnDiag]` and `[QuestDiag]` lines for runtime NPC registrations, adoptions, dragon deaths and relayed quest stages, to help track down the remaining reports.

#### Dragons
- Absorbed dragons' bones are removed once their cell unloads, so dragon skeletons no longer follow players around. This does the same as the community script fix without replacing a script. Durnehviir is left alone.
- A dead runtime dragon that its owner lets go of is removed on the server instead of being handed to the next player.

#### Items and trading
- A remote item drop whose reference the game created but could not find yet is looked up again for a few seconds, instead of staying missing. The game is never asked to create the same drop twice, and leftovers of removed drops are cleaned up (#66).
- The trade countdown keeps its deadline when the same state arrives again, and shows *Finalizing…* at zero until the server completes or cancels the trade (#68).

#### Server
- Setting or clearing the server password while the server runs is reflected in the server list (#64).
- A server list announcement that can't start its thread is skipped instead of stopping the server (#70).
- Plugin API: remote players are only scanned while a plugin has a Nearby channel, and unchanged peer lists are not copied every frame (#69).

### Changes in v1.8.7-17

#### PvP
- **Sneak detection between players**: with PvP on, another player's character now detects you the way an NPC does, by sight and by sound. Your sneak meter shows when another player has noticed you, and you can't stay hidden in plain view just with a high Sneak skill. Without PvP, other players still never reveal you.
- **Sneak attacks**: the bonus follows the game's own detection, so an unseen attacker gets it and an attacker the victim sees doesn't. Hits that land before the game's next detection update are judged on line of sight and the view cone. A sneaking archer shooting from beyond detection range keeps the bonus.

#### Melee with Precision
- Precision melee hits on other players and on NPCs owned by another client land more reliably. Precision used to drop a contact when the weapon read as standing still inside the target's body.

#### Trading and inventories
- Crafted enchanted items no longer merge with other enchantments on the same base item when they move through shared containers and inventories (issue #72).
- A trade can't be readied or opened when your live inventory couldn't be sent. The trade is cancelled cleanly instead of being checked against an old inventory (#60).
- The trade countdown runs in the trade window instead of resending both inventories five times a second. At zero it waits for the server to complete or cancel the trade (#68).

#### Parties and server list
- Party leaders can invite a player again after a refused invite, and invitations expire after 60 seconds (upstream #895, sfedev, issue #61).
- The server browser compares full build versions such as `v1.8.7-17` for the mismatch filter, *Join* and ping order. Before, it only compared `v1.8.7` (#62).
- `LiveServices:bAnnounceServer` is read in one place, so the server list entry, party leader time commands and the shared sleep threshold always agree, even after changing it while the server runs (#64).
- Server list announcements no longer read live server state from a detached thread. Shutdown waits for an announcement still being sent, with bounded timeouts (#70).

#### Time and voice
- Setting the time to 23:59 no longer jumps to the next day, and every minute converts both ways exactly (#65).
- A saved microphone that was unplugged when voice started is reopened when you open the voice menu after plugging it back in (#67).

### Earlier features and fixes (up to v1.8.7-16)
#### Features
- **Proximity voice chat**: built in and relayed through the game server, so it needs no separate program or port. Uses Opus. Servers turn it on with `Voice:bVoip`. Players pick an input device and *Connect to voip* in Settings, and can set per-player volumes and a noise gate from the player list.
- **Player-to-player trading**: invites, offers, ready-up countdown, crafted potions and enchanted items, and a trade invitation setting.
- **Name tags and privacy**: name tags above players with on/party/off filters, "Known names" (players outside your party show as *Stranger*), floating chat lines above heads, and Swedish strings.
- **Item drops** (upstream #913, draft by miredirex): dropped items are synced as server-tracked references. Other players' crafted potions spawn from their recipe.
- **Mod animation sync and `/wave`** (upstream #879, DJLegends).
- **Horse and mount sync** (upstream #957): remote horses run instead of sliding, and mount ownership, riders and dismounts sync between players.
- **PvP hostility**: with PvP on, two players become hostile only once one of them hurts the other or the other's summons, for 60 seconds after the last hit. Combat starts as against an NPC, and both players' summons go after the other player, or a closer enemy summon. A third player stays neutral until they join in, and summons never turn on their own owner.

#### Server settings
- `Gameplay:bAllowConsoleCommands` (default `true`). When `false`, commands typed into the console are refused, but the console still opens for reading reference ids, and mods can still run commands. `ToggleConsoleCommands` switches it while the server runs.
- `Voice:bVoip` (default `false`): proximity voice chat.
- `Gameplay:fGoldLossFactor`: values above 1.0 are now a flat amount of gold lost on death.
- Server settings can be overridden with environment variables (upstream #936).

#### Sync and stability fixes
- NPC ownership and inventories (upstream #932, miredirex): no stale updates after a missed transfer, no duplicate owners, outfits kept through assignment. Inventories wait until the NPC's body and process are loaded. A snapshot without worn items no longer strips a living NPC.
- Dead NPCs stay down when another player loads the cell.
- Exterior door and container locks sync across nearby cells.
- Large messages (big inventories, long mod lists) are no longer sent cut off.
- Sleeping or waiting advances the shared time (upstream #897).
- Weapon draw and sheathe state is restored when refused (upstream #898). Stale object replication bindings are cleaned up (upstream #891).
- Crash fixes: an activated object deleted before activation, a missing launched projectile, teleporting a remote actor into an unloaded exterior cell, and Papyrus natives that weren't ready at startup.
- Summons no longer get death items. Unresolved spells and shouts aren't equipped. Remote actors don't look crouched with different behavior mods. Torso-less remote players get an invisible body. Beast form leave and the Riften North Gate guard scene are fixed.
- Floating Subtitles can hook subtitles alongside Skyrim Together.
- PvP: the Disarm shout works on other players. As in the base game, it only disarms a target whose level is at most the shout's magnitude, and only a drawn weapon. Sneak attack damage no longer applies when the victim can see the attacker.
- PvP: the player whose character got the server's first id lost the caster on their spells against other players (disarms didn't land) and the attacker on their hits. The server no longer gives out that id.
- A mod's harmless script cloak (Campfire's Follower Delegate Spell, used by Last Seed) is no longer sent to other players.
- A crash no longer freezes the game: the crash line is written to the log before the dump, and the dump is written from a separate thread.
- Server list announces over IPv4 only. If still v6 make an issue.

### Playtest-only diagnostics
- Debug builds log dropped item claims, pickups, removals and local reference lookups, to track down simultaneous pickups (#63).
- mimalloc secure mode, F6/F7 and the console on tag builds, and the `[MeleeDiag]`, `[DmgDiag]`, `[DisarmDiag]` and `[PvpHostility]` lines are unchanged from -16.

## Getting started
To play Skyrim Together, go to the [nexus page](https://www.nexusmods.com/skyrimspecialedition/mods/69993).

For general information, go to the [TiltedEvolution Wiki](https://wiki.tiltedphoques.com/tilted-online/).

Check out the [build guide](https://wiki.tiltedphoques.com/tilted-online/technical-documentation/build-guide) for setup and development info on the project. When writing code, check the CODE_GUIDELINES.md and make sure to run clang-format!

## Reporting bugs
If you would like to report a bug please report them in the "Issues" tab on this page. Detailed and reproducible bug reports are of great importance for the development of the project.

## Contributing
Have some experience in C++, and want to help advance the project faster? Contribute!
- Check the issues, it's a good place to start when you don't know what to do.
- Fork the repository and create pull requests to this repository.
- Create pull requests to the "dev" branch, not to master.
- Try to keep your code clean, following the code guidelines.

## Main project source tree

* [**client/**](./Code/client): Skyrim SE client: engine hooks, reverse-engineered game types and the sync logic.
* [**immersive_launcher/**](./Code/immersive_launcher): `SkyrimTogether.exe`, which starts the game with the client loaded.
* [**immersive_elf/**](./Code/immersive_elf): `EarlyLoad.dll` helper DLL for the launcher. Detects if Mod Organizer 2 was injected first.
* [**tp_process/**](./Code/tp_process): Worker for the CEF (Chromium Embedded Framework) overlay.
* [**skyrim_ui/**](./Code/skyrim_ui): In-game UI, written in Angular/TypeScript.
* [**server/**](./Code/server): Game server (`STServer.dll`).
* [**server_runner/**](./Code/server_runner): Dedicated server executable that hosts the server DLL.
* [**encoding/**](./Code/encoding): Network message and struct definitions shared by the client and server.
* [**common/**](./Code/common), [**base/**](./Code/base): Shared utilities.
* [**components/**](./Code/components): Shared modules (console/settings, ESP loader, resources, ImGui).
* [**tests/**](./Code/tests): Unit tests.
* [**GameFiles/**](./GameFiles): Plugins, scripts and assets shipped with the mod.
* [**Libraries/**](./Libraries): Networking, hooking, reverse-engineering and UI libraries (git submodules).
* [**Tools/**](./Tools): Reverse-engineering and address scripts.

## License
[![GNU GPLv3 Image](https://www.gnu.org/graphics/gplv3-127x51.png)](http://www.gnu.org/licenses/gpl-3.0.en.html)

<img width="1057" height="390" alt="image" src="https://github.com/user-attachments/assets/1ddbab2a-f6be-40ff-b4ec-b3d51ba698b3" />
The original unmodified LICENCE file will be put in the root of packaged releases manually.
THIRD_PARTY_NOTICES.txt can be found in /SkyrimTogetherReborn, and /UI/3rdpartylicences.txt

TiltedEvolution is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
