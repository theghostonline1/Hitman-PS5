/*
 *     PS5 platform adapter for a local derivative of The Peacock Project.
 *     Copyright (C) 2026 hitman-ps5-net contributors
 *
 *     This program is free software: you can redistribute it and/or modify
 *     it under the terms of the GNU Affero General Public License as published by
 *     the Free Software Foundation, either version 3 of the License, or
 *     (at your option) any later version.
 *
 *     This program is distributed in the hope that it will be useful,
 *     but WITHOUT ANY WARRANTY; without even the implied warranty of
 *     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *     GNU Affero General Public License for more details.
 *
 *     You should have received a copy of the GNU Affero General Public License
 *     along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * HITMAN World of Assassination on PS5 (PPSA16387, content 01.017.000, engine 3.155).
 *
 * The console reaches this server through the hitman-server payload, which keeps the game on
 * http://127.0.0.1:8000 and forwards every request here (hitman-ps5-net,
 * docs/ARCHITECTURE_PS5_PEACOCK.md). The PS5 client is an H3 client: it uses the same services and
 * menus as PC, so it runs on the normal H3 routers with `req.gameVersion === "h3"`. This module
 * holds only what differs, each item backed by the client binary (docs/PS5_GHIDRA_FINDINGS.md):
 *
 *  - config: fetched from the bare domain (`GET /`) with audience `ps4-prod`, and the client keeps
 *    the Versions[] entry whose GAME_VER major matches its own `8.12.0` (sub_c431be, sub_c56280).
 *  - login: `grant_type=external_psn` with `psn_userid` (the PSN account id) and `psn_onlineid`.
 *  - the `Version` header the client sends is the GAME_VER it was given (sub_c43302).
 *  - PSN has no ownership API reachable from here; see {@link Ps5H3EntitlementStrategy}.
 */

import type { Request } from "express"
import { existsSync, readFileSync, statSync } from "fs"
import { resolve } from "path"
import type { ServerConnectionConfig, Unlockable } from "../types/types"
import { H3_EPIC_ENTITLEMENTS } from "../platformEntitlements"
import { getFlag } from "../flags"
import { log, LogLevel } from "../loggingInterop"

/** online_VersionConfigName in the PS5 client. */
export const PS5_CONFIG_NAME = "ps4-prod"
/** The client's own version string (literal in sub_c431be). */
export const PS5_GAME_VER = "8.12.0"
/** What the client sends back as `gs` in its OAuth form. */
export const PS5_REQUESTED_AUDIENCE = "ps4-prod_8"
/** jwt.pis for PS5 logins; index.ts maps it to the H3 server version like Steam/Epic H3. */
export const PSN_NAMESPACE_H3 = "psn:hitman3"
/** jwt.platform for PS5 logins. */
export const PSN_PLATFORM = "psn"

/** The WoA "standard" entitlements: base game plus the H1/H2 legacy locations. */
const H3_BASE_ENTITLEMENTS = [
    "a3509775467d4d6a8a7adffe518dc204", // WOASTANDARD
    "0b59243cb8aa420691b66be1ecbe68c0", // H1STANDARD
    "391d08a543dc43a083eb50246916a291", // H3PASSH2
]

/**
 * Whether a request comes from the PS5 game client. The hitman-server proxy marks every request
 * it forwards from the console; the client's own User-Agent is `hitman6/<ver>/sceCURL`.
 */
export function isPs5GameRequest(req: Request): boolean {
    return (
        req.header("X-HS-Peer") === "loopback" ||
        /\bsceCURL\b/.test(req.header("User-Agent") ?? "")
    )
}

/** Turns the PC config built in index.ts into the shape the PS5 client accepts. */
export function applyPs5ServerConfig(config: ServerConnectionConfig): void {
    const v = config.Versions[0]
    v.Name = PS5_CONFIG_NAME
    v.GAME_VER = PS5_GAME_VER
    v.SERVER_VER.GlobalAuthentication.RequestedAudience = PS5_REQUESTED_AUDIENCE
}

/**
 * The dynamic resources package for PS5, or undefined when it has not been built.
 *
 * After mounting the package it downloads, the PS5 client loads
 * `[assembly:/repository/pro.repo](fullgame,dynamic).ps5_repo` (sub_130ba38) and goes offline with
 * "Loading Online Repository FAILED" without it (sub_c49776). No PS5 game package contains that
 * resource (IOI's PS5 package delivered it), unlike PC builds, so Peacock's PC package is not
 * enough. hitman-ps5-net's tools/ps5_dynamic_resources.py builds one from the console's own
 * repository plus Peacock's resources. It is derived from the player's game files, so it lives
 * in the data directory (`ps5Package` flag, relative to the working directory), not in the
 * repository.
 */
export function ps5DynamicResourcesPath(): string | undefined {
    const path = resolve(String(getFlag("ps5Package")))
    return existsSync(path) ? path : undefined
}

let ps5Repository: { mtimeMs: number; ids: Set<string> } | undefined
let ps5RepositoryChecked = { path: "", at: 0 }

/**
 * Item ids in the player's own game, written by hitman-ps5-net server/js/ps5pkg.js next to the
 * package. Undefined when there is no such file (no package built yet, or not on a console).
 * The file is checked for changes at most every 2 s: a menu asks once per item and per challenge.
 */
function ps5RepositoryIds(): Set<string> | undefined {
    const path = resolve(String(getFlag("ps5Package"))).replace(
        /\.rpkg$/,
        ".ids.json",
    )
    const now = Date.now()

    if (
        ps5RepositoryChecked.path === path &&
        now - ps5RepositoryChecked.at < 2000
    ) {
        return ps5Repository?.ids
    }

    ps5RepositoryChecked = { path, at: now }

    try {
        const { mtimeMs } = statSync(path)

        if (ps5Repository?.mtimeMs !== mtimeMs) {
            ps5Repository = {
                mtimeMs,
                ids: new Set(JSON.parse(readFileSync(path, "utf8"))),
            }
        }
    } catch {
        ps5Repository = undefined
        return undefined
    }

    return ps5Repository.ids
}

/**
 * Whether the player's game has everything this challenge rewards. A challenge that drops an item
 * the game doesn't have is later PC content the game has no text for either, so it showed as
 * ['UI_CHALLENGES_NORTHSEA_COMMUNITY_CHALLENGE_LUKE_NAME] on an empty tile (Isle of Sgail, reported
 * 11-11; its Speedrunner suit isn't in the 01.038/01.041 repository). Always true off the console.
 */
export function challengeIsInPs5Game(
    drops: readonly string[] | undefined,
    unlockableById: (id: string) => Unlockable | undefined,
): boolean {
    if (!drops?.length || !ps5RepositoryIds()) {
        return true
    }

    return drops.every((drop) => {
        const unlockable = unlockableById(drop)
        return !unlockable || isInPs5Repository(unlockable)
    })
}

/**
 * Whether the player's game has this loadout item. Peacock's list is the PC one, with DLC that was
 * never on PS5. The client finds an item's name and image in its repository and spawns it from
 * there, so one that isn't in it shows as a raw token on an empty tile and never spawns.
 */
export function isInPs5Repository(unlockable: Unlockable): boolean {
    const id = unlockable.Properties.RepositoryId

    if (!id || !["gear", "weapon", "disguise"].includes(unlockable.Type)) {
        return true
    }

    return ps5RepositoryIds()?.has(id.toLowerCase()) ?? true
}

/** Init's `serverversion` for PS5: the client's own version, as the working native server sent. */
export const PS5_INIT_SERVER_VERSION = `${PS5_GAME_VER}.0`

export type PsnLogin = {
    accountId: string
    onlineId: string
}

/**
 * Validates the PSN fields of an `external_psn` OAuth form (network map 4.2): psn_userid is the
 * numeric account id from sceNpGetAccountIdA, psn_onlineid the 3-16 character online id.
 */
export function parsePsnLogin(body: {
    psn_userid?: string
    psn_onlineid?: string
    product_id?: string
}): PsnLogin | undefined {
    const accountId = body.psn_userid ?? ""
    const onlineId = body.psn_onlineid ?? ""

    if (!/^\d{1,20}$/.test(accountId)) {
        log(LogLevel.WARN, "PS5 login without a valid psn_userid", "ps5")
        return undefined
    }

    if (onlineId && !/^[A-Za-z0-9_-]{1,16}$/.test(onlineId)) {
        log(LogLevel.WARN, "PS5 login with a malformed psn_onlineid", "ps5")
        return undefined
    }

    if (body.product_id && !/^[A-Z]{4}\d{5}/.test(body.product_id)) {
        log(
            LogLevel.WARN,
            `PS5 login for unknown product ${body.product_id}`,
            "ps5",
        )
        return undefined
    }

    return { accountId, onlineId }
}

/**
 * Entitlements for a PS5 profile, in the platform-id form the inventory filters use (inventory.ts
 * checks Epic catalog ids and Steam app ids).
 *
 * The PS5 client never asks for platform entitlements; it pushes its own list with
 * SetClientEntitlements, in PSN's format, after the login has already been answered. There is no
 * mapping from PSN entitlement labels to these ids yet (the labels are logged by ps5Router.ts so
 * one can be built), so PSN ownership is not checked here. Whether the console itself refuses
 * DLC content it has no licence for is not verified. `ps5Entitlements = ALL` grants every H3
 * entitlement Peacock knows; `BASE` only the standard edition.
 */
export class Ps5H3EntitlementStrategy {
    get(): string[] {
        return getFlag("ps5Entitlements") === "BASE"
            ? [...H3_BASE_ENTITLEMENTS]
            : [...H3_EPIC_ENTITLEMENTS]
    }
}
