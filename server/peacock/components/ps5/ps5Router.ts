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
 * Routes for the calls the PS5 client makes that the H3 routers do not cover. Everything else
 * (menus, contracts, sessions, events, challenges, progression, Freelancer) is served by the
 * normal routers; see docs/PS5_API_MATRIX.csv in hitman-ps5-net for the full map.
 */

import { NextFunction, Request, Response, Router } from "express"
import { json as jsonMiddleware } from "body-parser"
import type { RequestWithJwt } from "../types/types"
import { gameDifficulty } from "../utils"
import { log, LogLevel } from "../loggingInterop"
import { startContractSession } from "../2016/legacyContractHandler"
import { isPs5GameRequest, PS5_CONFIG_NAME, PS5_GAME_VER } from "./ps5Platform"

/**
 * The PS5 client fetches its config from the bare config domain ("https://{0}", patched to http
 * by hitman-server), not from /config/{audience}/{version}. Send it to the config route with the
 * client's audience and version. Browsers keep getting the web UI at "/".
 */
export function ps5RootConfigRewrite(
    req: Request,
    _res: Response,
    next: NextFunction,
): void {
    if (
        (req.method === "GET" || req.method === "HEAD") &&
        req.path === "/" &&
        isPs5GameRequest(req)
    ) {
        const q = req.url.indexOf("?")
        req.url = `/config/${PS5_CONFIG_NAME}/${PS5_GAME_VER.replaceAll(".", "_")}${
            q >= 0 ? req.url.slice(q) : ""
        }`
        log(LogLevel.DEBUG, `PS5 config request on / -> ${req.url}`, "ps5")
    }

    next()
}

// 3.230.1 replaced the H1_LEGACY_STANDARD and H2_LEGACY_STANDARD entitlements with one per
// location, and Peacock hands out the new names. The 01.017 client predates that and treats the
// H1/H2 locations as not owned, so its answers name them the old way. hitman-server says which
// build it patched in X-HS-Build. Mapping found by Scriv on the USA copy (PPSA16388).
const H1_LOCATIONS =
    /^LOCATION_(PARIS|COASTALTOWN|MARRAKECH|BANGKOK|COLORADO|HOKKAIDO)$/
const H2_LOCATIONS =
    /^LOCATION_(NEWZEALAND|MIAMI|COLOMBIA|MUMBAI|NORTHAMERICA|NORTHSEA|AUSTRIA)$/

export function legacyEntitlement(ent: string): string {
    if (H1_LOCATIONS.test(ent)) return "H1_LEGACY_STANDARD"
    if (H2_LOCATIONS.test(ent)) return "H2_LEGACY_STANDARD"
    return ent
}

function isLegacyBuild(build: string | undefined): boolean {
    return typeof build === "string" && build.startsWith("01.017.")
}

/** Calls fn on every array under an "Entitlements" key; true if fn ever returned true. */
function eachEntitlementList(
    value: unknown,
    fn: (list: unknown[], owner: Record<string, unknown>) => boolean,
): boolean {
    if (Array.isArray(value)) {
        let hit = false
        for (const v of value) hit = eachEntitlementList(v, fn) || hit
        return hit
    }
    if (!value || typeof value !== "object") return false
    let hit = false
    const obj = value as Record<string, unknown>
    for (const key of Object.keys(obj)) {
        const v = obj[key]
        if (key === "Entitlements" && Array.isArray(v)) hit = fn(v, obj) || hit
        else hit = eachEntitlementList(v, fn) || hit
    }
    return hit
}

/**
 * The legacy entitlement names in a response body for the 01.017 client. Shared objects (configs
 * are often sent as they are) are never changed: the body is copied first when anything maps.
 */
export function withLegacyEntitlements<T>(body: T): T {
    const maps = (list: unknown[]) =>
        list.some((e) => typeof e === "string" && legacyEntitlement(e) !== e)
    if (!eachEntitlementList(body, maps)) return body
    const copy = JSON.parse(JSON.stringify(body)) as T
    eachEntitlementList(copy, (list, owner) => {
        const out: unknown[] = []
        for (const e of list) {
            const v = typeof e === "string" ? legacyEntitlement(e) : e
            if (!out.includes(v)) out.push(v)
        }
        owner.Entitlements = out
        return true
    })
    return copy
}

export function ps5LegacyEntitlements(
    req: Request,
    res: Response,
    next: NextFunction,
): void {
    if (isPs5GameRequest(req) && isLegacyBuild(req.header("X-HS-Build"))) {
        const json = res.json.bind(res)
        res.json = (body?: unknown) => json(withLegacyEntitlements(body))
    }
    next()
}

/** Difficulty as sent by the client (gameDifficulty values); anything else is normal. */
function sessionDifficulty(value: unknown): number {
    const allowed: number[] = Object.values(gameDifficulty)
    return typeof value === "number" && allowed.includes(value)
        ? value
        : gameDifficulty.normal
}

/** Mounted at /authentication/api/userchannel/ ahead of the profile router. */
export const ps5UserChannelRouter = Router()

// The PS5 client starts sessions with ContractSessionsService/Start {profileId, contractId,
// difficultyLevel} while online (sub_9a0b9c), like H1/H2 did. Same engine call as the legacy
// route, with the difficulty the client asked for.
ps5UserChannelRouter.post(
    "/ContractSessionsService/Start",
    jsonMiddleware(),
    // @ts-expect-error Has jwt props.
    (req: RequestWithJwt, res) => {
        startContractSession(
            req,
            res,
            sessionDifficulty(req.body?.difficultyLevel),
        )
    },
)

// The PS5 client posts ReportContract {contractId, reason} (sub_b371c6); upstream only has the
// GET form, which answers {}.
ps5UserChannelRouter.post(
    "/ReportingService/ReportContract",
    jsonMiddleware(),
    (req, res) => {
        log(
            LogLevel.INFO,
            `ReportContract ${String(req.body?.contractId)} (${String(req.body?.reason)})`,
            "ps5",
        )
        res.json({})
    },
)

// Same answer as upstream ("null"); the PS5 list of PSN entitlements is logged so a mapping to
// the ids the inventory filters use can be built (ps5Platform.ts Ps5H3EntitlementStrategy).
ps5UserChannelRouter.post(
    "/ProfileService/SetClientEntitlements",
    jsonMiddleware({ limit: "1Mb" }),
    (req, res) => {
        const ents: unknown = req.body?.entitlements

        if (Array.isArray(ents)) {
            log(
                LogLevel.INFO,
                `PS5 client entitlements (${ents.length}): ${JSON.stringify(ents).slice(0, 2000)}`,
                "ps5",
            )
        }

        res.json("null")
    },
)

/**
 * Mounted after every userchannel router: a PS5 call nothing answered is logged with its body
 * (secrets are not sent in userchannel bodies) and falls through to the 404 handler. These are the
 * methods the client can call that upstream has no handler for; the log gives their request
 * shape for the matrix.
 */
export function ps5UnhandledUserChannelLogger(
    req: Request,
    _res: Response,
    next: NextFunction,
): void {
    if (!isPs5GameRequest(req)) {
        next()
        return
    }

    const report = (body: string) => {
        log(
            LogLevel.WARN,
            `PS5 call with no handler: ${req.method} ${req.originalUrl} body ${body.slice(0, 1000)}`,
            "ps5",
        )
        next()
    }

    if (req.readableEnded) {
        // an earlier router parsed the body already
        report(req.body === undefined ? "" : JSON.stringify(req.body))
        return
    }

    const chunks: Buffer[] = []
    req.on("data", (c: Buffer) => chunks.push(c))
    req.once("end", () => report(Buffer.concat(chunks).toString("utf8")))
}
