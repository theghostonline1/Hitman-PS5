# Modifications (Hitman PS5)

This is a modified version of [Peacock](https://github.com/thepeacockproject/Peacock) by The Peacock
Project and its contributors, changed by theghostonline and the Hitman PS5 contributors between
2026-10-15 and 2026-12-30 so that HITMAN World of Assassination works with it on a PS5. It is released
under the same licence, AGPL-3.0 (`LICENSE`), and comes without any warranty. It is not affiliated with
or endorsed by The Peacock Project: please don't take problems with it to them.

Based on Peacock v8.9.1, upstream commit `e6dd6ab8` (27 commits after the v8.9.1 tag).

This folder is the complete source of the server inside `hitman-qjs`, and this repository is everything
else that payload is built from. The commit named "Peacock e6dd6ab8 (v8.9.1 and 27 commits), unmodified" holds upstream's files as
they were, so `git diff` against it shows every change; `scripts/check-peacock.py` checks that this file
names them all. Home page and releases: https://github.com/theghostonline1/Hitman-PS5

## What is different, and in which files

- **The PS5 as a platform** (2026-10-15): the game's requests, its PSN sign-in, its entitlements and its
  resource package.
  `components/ps5/ps5Platform.ts`, `components/ps5/ps5Router.ts` (new), `components/index.ts`,
  `components/oauthToken.ts`, `components/profileHandler.ts`, `components/databaseHandler.ts`,
  `components/types/types.ts`, `components/generatedPeacockRequireTable.ts`, `components/flags.ts`,
  `components/menus/menuSystem.ts`, `components/2016/legacyContractHandler.ts`
- **Events that arrive twice** (2026-10-15): the PS5 sends a whole batch again when an answer was lost, so an event that
  was already counted is skipped. `components/eventHandler.ts`
- **Profiles the game saves without every key** (2026-10-15): `components/utils.ts`
- **No scores from a PS5 on the PC community's leaderboards** (2026-10-15): `components/scoreHandler.ts`
- **The name in the menus** (2026-10-15, credit and links 2026-12-28): the interface says Hitman PS5, so nobody takes it for the
  original. The credit to Peacock is on the hub tile and in the online terms.
  `components/ps5/branding.ts` (new), `components/menus/hub.ts`, `components/menus/settings.ts`, `resources/locale.json`,
  `static/DashboardCategoryEscalation.json`, `static/DynresModal.json`, `static/EiderDashboard.json`,
  `static/EscalationCodenames.json`, `static/H2DashboardTemplate.json`, `static/LegacyHubTemplate.json`,
  `static/PrivacyPolicy.json`, `static/Roadmap.json`
- **The store as it is on a PS5** (2026-10-15, 2026-10-16): titles the game has no text for, and without the packs that were never sold there.
  `components/ps5/ps5_store_strings.json` (new), `static/StoreData.json`
- **Without the Noni and Persimmon arcades**, which were never on the PS5 (2026-10-16).
  `components/contracts/elusiveTargetArcades.ts`, `components/contracts/missionsInLocation.ts`,
  `contractdata/ARCADE/_ARCADE_CHALLENGES.json`; removed: `contractdata/ARCADE/NONI/`, `contractdata/ARCADE/PERSIMMON/`
- **Updates from the hub tile** (2026-10-16, 2026-10-18): it looks for a new release, checks the download against its SHA-256 and installs
  both payloads. `components/ps5/ps5Updater.ts` (new)
- **The 01.017 game** (2026-10-21) gets the entitlement names it knows; the mapping is Scriv's. `components/ps5/ps5Router.ts`, `components/index.ts`
- **Nothing the player's game doesn't have** (2026-11-02, 2026-11-16): items and challenges from newer versions stay hidden, and a saved suit that
  isn't there falls back to the default one. `components/inventory.ts`, `components/menus/planning.ts`,
  `components/candle/challengeHelpers.ts`
- **Pictures the picture host doesn't have** (2026-12-30): the menus show a stand-in instead of an empty tile, and the log names each
  one once. A picture kept on disk is served as a picture, not as text. `components/menus/imageHandler.ts`,
  `components/menus/menuSystem.ts`, `components/ps5/ps5Pictures.ts` (new; drawn by `scripts/stand_in_picture.py`)
- **Tests:** `tests/src/ps5Platform.test.ts`, `tests/src/ps5LegacyEntitlements.test.ts`, `tests/src/ps5Branding.test.ts`,
  `tests/src/ps5Pictures.test.ts` (new)
- **Files that weren't in upstream's repository:** `PS5-CHANGES.md` (this one) and `THIRDPARTYNOTICES.txt`, the licences of the packages the bundle
  contains, which Peacock's own build writes

## Building it

Node 24 or newer, in this folder: `node .yarn/releases/yarn-*.cjs install`, then `node .yarn/releases/yarn-*.cjs build`. That
makes `chunk0.js`, which `make -C .. hitman-qjs.elf` builds into the payload with QuickJS.
