# HITMAN PS5 Online

[![Buy Me a Coffee](https://img.shields.io/badge/Buy_Me_a_Coffee-Support_this_project-8466FF?style=for-the-badge&logo=buymeacoffee&logoColor=white)](https://buymeacoffee.com/theghostonline) [![Ko-fi](https://img.shields.io/badge/Ko--fi-8466FF?style=for-the-badge&logo=kofi&logoColor=white)](https://ko-fi.com/theghostonline) [![Discord](https://img.shields.io/badge/Discord-%23hitman--ps5-8466FF?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/J7mgmJkA9h)

HITMAN World of Assassination (`PPSA16387`) online again on a jailbroken PS5,
with no IOI servers involved and no PC needed. Two payloads do everything on
the console: one patches the game, the other runs the server. The online hub,
menus, missions, scoring and progression all work.

**Built on Peacock by The Peacock Project and its contributors, AGPL-3.0.** The game modes, contracts,
challenges and progression are their work: [github.com/thepeacockproject/Peacock](https://github.com/thepeacockproject/Peacock).
On a PC, use Peacock itself. This is a modified version for the PS5, and it's not affiliated with or
endorsed by The Peacock Project, so please bring problems with it here and not to them.

## What works

Tested on a PS5 on firmware 13.60:

- Connects to the online hub
- Story, Destinations, Campaigns, Store, Career and Freelancer load
- Plan, play and finish missions
- Score, XP and mastery save and stick across restarts
- Runs with the PC switched off

## How it works

```
HITMAN 3  ->  hitman-server (game patch + proxy)  ->  hitman-qjs (the server)
              everything on the PS5
```

`hitman-server` patches the running game in memory so it talks to `127.0.0.1`
instead of IOI, keeps the PSN checks happy offline, and passes every request
on. `hitman-qjs` is the server. Nothing on disk is changed.

On first start `hitman-qjs` builds the PS5 resource package from your own game
files, straight from the console. It rebuilds it by itself after a game update.

## Requirements

- A jailbroken PS5 that loads payloads (tested with Payload Manager 0.6.1 on 13.60)
- HITMAN 3 `PPSA16387`, version 01.017.000, 01.041.000 or 01.043.000 (thanks to
  malla), including the 01.041 low firmware backport. 01.038.000 dumps work too,
  they carry the 01.041 game.
- HITMAN 3 USA `PPSA16388`, version 01.017.000 (thanks to Scriv)
- HITMAN 3 USA disc `PPSA02124`, version 01.041.000 (thanks to KleinIsReallyKirito)
- Internet on the PS5 helps: item pictures in the menus come from Peacock's
  image server. Everything else works offline.

## Install

Grab these from the [latest release](https://github.com/theghostonline1/Hitman-PS5/releases/latest):
`Hitman-PS5-PPSA99493.zip`, `hitman-server-0.5.5.elf` and `hitman-qjs-0.5.5.elf`.

1. **Install the app.** Unzip `Hitman-PS5-PPSA99493.zip` into `/data/homebrew` and mount it
   like your other folder apps. It shows up in the Media tab as HITMAN 3 Online.
2. **Add both .elf files to Payload Manager.** Upload them in Payload Manager's web page
   (they go to `local/hitman-server` and `local/hitman-qjs`).
3. **Open the app and press Start the server.** Turn on Start with the console in
   Settings and it's there after every reboot.
4. **Start the game.** Press Start the game in the app, or start HITMAN 3 yourself once
   the app says Ready for the game.

The app is a Media app, so it opens over the game without closing it. It shows what the server sees, and Report sends me the logs when something's wrong.

Not using Payload Manager (etaHEN, OnionHEN and so on)? Autoload both payloads and start
HITMAN 3 once they're running. The app still shows everything, it just can't start them for you.

## Coming from the computer backend

Your progress lives in the backend folder on your computer. To keep it:

1. Copy the backend's `userdata` folder to the PS5 as `/data/hitman-qjs/userdata`
   (FTP is fine).
2. Delete `/data/hitman-server/config.ini` on the PS5, or take the
   `upstream = ...` line out of it. With that line it still uses the computer.
3. Install the two payloads as above.

The computer backend isn't needed after that.

## Using it

Your progress is saved on the PS5 in `/data/hitman-qjs/userdata`. Keep that
folder when you update.

The Hitman PS5 tile in the hub checks for updates and installs them on the
console.

## Troubleshooting

- Open the app. The Server tab names what's wrong: a cut-off download, a game version the
  server doesn't know, a crash. Report sends everything I need to fix it, and you get a
  report number to post on Discord. Status is at [theghostonline.dev/srv](https://theghostonline.dev/srv).
- `http://<ps5-ip>:8000/healthz` shows the payload version, whether the server
  is running, and the game's online state.
- Logs on the PS5: `/data/hitman-server/server.log` and `/data/hitman-qjs/server.log`.
- The game stays on "connecting" and its online state is 6? It waits for the PSN sign-in and
  hasn't asked the server for anything yet. Close the game, check that the server is running, then
  start the game again. `server.log` says what it was waiting for.
- "Failed to fetch version information for the Hitman server"? `hitman-qjs`
  isn't running yet. `hitman-server` starts it within about 15 seconds and
  healthz shows what it's doing. You can also load `hitman-qjs` from Payload
  Manager by hand.
- "Resource package has not been loaded" after login? Close HITMAN 3 and start
  it again while both payloads are running. If it keeps showing,
  `/data/hitman-qjs/server.log` says where it looked for your game files.
- Progress gone after a restart? The game may have logged in to a new, empty profile
  (the Server tab then shows a warning naming your earlier one). Your old profile is
  still there: `http://<ps5-ip>:8000/admin/profiles` lists the profiles with their
  levels, and `POST /admin/relink?account=<PSN account id>&profile=<profile id>`
  links your account back to the one you want; restart the game afterwards. From
  another machine this needs `lan_access = full` in `/data/hitman-server/config.ini`.
  A copy of `userdata` is also kept in `/data/hitman-qjs/backups` at every start.
- Peacock's web page isn't reachable from other machines by default. To open
  it, put `lan_access = full` in `/data/hitman-qjs/config.ini` and reload it.
- Still stuck? [Open an issue](https://github.com/theghostonline1/Hitman-PS5/issues)
  with your firmware and game version.

## Other firmware and game versions

Each HITMAN 3 build needs its own patch table, so a version that isn't listed
above won't patch yet. To get yours added, send me two files from your dump of
it: the decrypted `eboot.bin` and `sce_sys/param.json`. Send them to me in a DM on Discord, not in a public channel or an issue.

Only tested on firmware 13.60 so far. On other firmware, pick the Tester role and your firmware in Channels & Roles on [Discord](https://discord.gg/PU9Er858Qp), then post in #hitman-ps5-testing with your
firmware, game version, what happened and `/data/hitman-qjs/server.log`.

## Building

```sh
cd server/peacock                                  # Peacock with the PS5 changes (Node 24+)
node .yarn/releases/yarn-*.cjs install && node .yarn/releases/yarn-*.cjs build && cd ../..
make -C server hitman-server.elf hitman-qjs.elf    # both payloads
make -C server test                                # the tests, on your computer
scripts/package-console.sh <version>               # a release: both payloads and the source zip, in dist/
```

Both need [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) with jansson, sqlite3, curl and zstd. For
firmware 14.xx it has to be newer than v0.50; `scripts/check-firmware.py` says which firmwares a payload starts on.

The app in `app/hitman-server` runs on [PS5 React](https://github.com/half144/ps5-react).
`scripts/get-ps5-react.sh` fetches it and applies `app/ps5-react.patch`, then
`npm run build -- --app-dir ../app/hitman-server` from `ps5-react` builds it.

## Support

If it brought your HITMAN back online, you can buy me a coffee.

<a href="https://buymeacoffee.com/theghostonline"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-violet.png" alt="Buy Me a Coffee" height="50"></a> <a href="https://ko-fi.com/theghostonline"><img src="https://raw.githubusercontent.com/theghostonline1/.github/main/assets/kofi-button.png" alt="Support on Ko-fi" height="50"></a>

Can't donate? A star or a bug report with your firmware and game version helps too.
Every release gets posted on Discord, and it's the quickest place to get help: [#hitman-ps5](https://discord.gg/J7mgmJkA9h).

## Credits

The server is a modified version of [Peacock](https://github.com/thepeacockproject/Peacock) by The Peacock
Project and [everyone who works on it](https://github.com/thepeacockproject/Peacock/graphs/contributors).
The game modes, contracts, challenges and progression come from there, and without it there would be nothing
to play online here. If you like this, their project deserves the thanks first.
This project isn't affiliated with Peacock.

What gets it working on PS5 was built here: both payloads (patching
the game, the PSN checks, the proxy), the layer that lets Peacock run on the
console, the PS5 changes to Peacock, the PS5 resource package builder, the
in-game updater, and the reverse engineering of the PS5 version of the game.
Every change made to Peacock is listed, file by file, in
[server/peacock/PS5-CHANGES.md](server/peacock/PS5-CHANGES.md).

Thanks to Scriv for getting the USA version (`PPSA16388`) running and sharing
how.

`hitman-qjs` also uses [QuickJS-ng](https://github.com/quickjs-ng/quickjs) (MIT),
[buffer](https://github.com/feross/buffer) (MIT) and Mozilla's CA certificates
(MPL-2.0). Their licenses are in `server/third_party` and `server/js/vendor`.

Games run straight from their .pkg are read with a C port of the Kraken decoder in
[kraken-mount](https://github.com/quer3q/kraken-mount) by quer3q (GPL-3.0-or-later, `server/src/kraken.h`).

## License

AGPL-3.0, see [LICENSE](LICENSE). This repository is the full source code of both payloads and the app, with
the modified Peacock in `server/peacock` (its own [licence](server/peacock/LICENSE), copyright notices and
[third-party notices](server/peacock/THIRDPARTYNOTICES.txt) included). Each release also has it as
`hitman-ps5-src-<version>.zip`.

## Disclaimer

A preservation project for people who own the game. Not affiliated with IOI or
Sony. No game files are included.
