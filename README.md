```
 _____
/  ___|
\ `--.   ___  _ __ __   __  ___  _ __
 `--. \ / _ \| '__|\ \ / / / _ \| '__|
/\__/ /|  __/| |    \ V / |  __/| |
\____/  \___||_|     \_/   \___||_|
 _____                                       .------------------------.
/  __ \                                      | >_ [Island] Rex: hi!_  |     ((( o )))
| /  \/  ___   _ __ ___   _ __ ___   ___     '-----.  .---------------'         |
| |     / _ \ | '_ ` _ \ | '_ ` _ \ / __|          | /                         /|\
| \__/\| (_) || | | | | || | | | | |\__ \          |/  [Discord] Sue: o/      / | \
 \____/ \___/ |_| |_| |_||_| |_| |_||___/                                    /  |  \
```

Cross-server chat for ARK clusters. Global chat links every map in a cluster and relays to and
from Discord through one bot per cluster. It also covers chat styling by group, tribe or player,
moderation (mutes, anti-spam, word filter), Discord account linking, live player and admin lists,
button panels, and an RCON Commander for admins. Data is stored in MariaDB.

**Status: complete.** Both versions and the bot are tested and running in production.
No new feature sets will be added beyond what is presented here.

**Last maintenance release before the server API's fmt/spdlog update.** Version 1.4 works on every API version and
fork that uses the old spdlog 0.16 / fmt 4.1, and stays available under Releases. The updated API is planned to keep
loading plugins built for the old one. Once the next version of this plugin is out, 1.4 is marked as deprecated and
gets no more patches.

| Folder | Part | Runs on | Player key |
|---|---|---|---|
| [`ASA`](ASA/README.md) | ARK: Survival Ascended plugin, [AsaApi](https://github.com/bushome/AsaApi) at `ASA/extern/AsaApi` | each game server | EOS ID |
| [`ASE`](ASE/README.md) | ARK: Survival Evolved plugin, [AseApi, Aquatica build](https://github.com/bushome/AseApi-Aquatica) at `ASE/extern/AseApi` | each game server | SteamID64 |
| [`Bot`](Bot/README.md) | Discord bot (.NET 10, single exe) | one per cluster, outside the server folders | — |

`ASA` and `ASE` are self-contained Visual Studio solutions. `Bot` is a .NET solution. Clone with submodules:

```
git clone --recurse-submodules https://github.com/bushome/ServerComms.git
```

or, in an existing clone:

```
git submodule update --init --recursive
```

Each cluster uses its own `servercomms` MariaDB database, its own Discord channels and its own bot
token. The plugin and the bot are separate installs that talk only through that database. Never
put the bot in `ArkApi\Plugins\`. The plugin creates its tables on first start, and the bot runs
its own schema migrations. `src/ChatLogic.h` is the same in both plugin folders and is covered by
`tests/logic_tests.cpp`. `src/Main.cpp` and the project files differ by API.

Releases ship three zips: `ServerComms-ASA.zip`, `ServerComms-ASE.zip` and `ServerComms.Bot.zip`
(the self-contained bot, no .NET install needed). Install, commands, configuration and build steps
are in each folder's README.

## Version 1.4

[Download](https://github.com/bushome/ServerComms/releases/tag/v1.4). ASA and ASE. Existing configs and databases keep working.

- Bot: a command whose reply gets lost is never sent a second time or to another map, and quick clicks no longer get past a button's cooldown.
- Bot: a button for a player goes to the map they joined last. A role or nickname that could not be set for a new link is tried again.
- A message the database refuses is dropped instead of holding up the chat of its map.
- After an outage, messages older than five minutes are not shown in game.
- `/linkDiscord` reports success only when the link was saved. Mutes and unmutes are kept and written again when the database was away.
- Reloading with changed database settings waits a few seconds at most for a host that does not answer.

## Development

Developed with AI assistance (Claude Opus 5.5 and Codex GPT 6.2 Sol). Every change was reviewed and tested on a dedicated test server
before going live.
Work from 2026-12-21 onward uses Claude Opus 5.6 in place of Opus 5.5.

Coding conventions and the review and testing process: [bushome/standards](https://github.com/bushome/standards).
