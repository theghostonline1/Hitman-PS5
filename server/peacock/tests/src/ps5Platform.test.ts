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

/* eslint-disable @typescript-eslint/no-explicit-any */
import { describe, expect, beforeEach, vi, it } from "vitest"
import { mkdtempSync, writeFileSync } from "fs"
import { tmpdir } from "os"
import { join } from "path"
import { verify } from "jsonwebtoken"
import axios from "axios"
import {
    applyPs5ServerConfig,
    challengeIsInPs5Game,
    isInPs5Repository,
    isPs5GameRequest,
    parsePsnLogin,
    PSN_NAMESPACE_H3,
} from "../../components/ps5/ps5Platform"
import {
    error400,
    handleOAuthToken,
    JWT_SECRET,
    OAuthTokenResponse,
} from "../../components/oauthToken"
import { isReplayedEvent } from "../../components/eventHandler"
import * as flags from "../../components/flags"
import * as databaseHandler from "../../components/databaseHandler"
import type {
    ClientToServerEvent,
    ContractSession,
    ServerConnectionConfig,
    UserProfile,
} from "../../components/types/types"
import { mockRequestWithJwt } from "../helpers/testHelpers"

describe("ps5Platform", () => {
    it("accepts the console's PSN login fields", () => {
        expect(
            parsePsnLogin({
                psn_userid: "1000000000000000001",
                psn_onlineid: "Player1",
                product_id: "PPSA16387",
            }),
        ).toEqual({ accountId: "1000000000000000001", onlineId: "Player1" })
    })

    it("refuses malformed PSN logins", () => {
        expect(parsePsnLogin({})).toBeUndefined()
        expect(parsePsnLogin({ psn_userid: "12ab" })).toBeUndefined()
        expect(
            parsePsnLogin({ psn_userid: "1", psn_onlineid: "a b" }),
        ).toBeUndefined()
        expect(
            parsePsnLogin({ psn_userid: "1", product_id: "../etc" }),
        ).toBeUndefined()
    })

    it("turns the PC config into the ps4-prod shape", () => {
        const config = {
            Versions: [
                {
                    Name: "pc-prod",
                    GAME_VER: "8.25.0",
                    SERVER_VER: {
                        GlobalAuthentication: {
                            RequestedAudience: "pc-prod_8",
                        },
                    },
                },
            ],
        } as unknown as ServerConnectionConfig

        applyPs5ServerConfig(config)

        const v = config.Versions[0] as any
        expect(v.Name).toBe("ps4-prod")
        expect(v.GAME_VER).toBe("8.12.0")
        expect(v.SERVER_VER.GlobalAuthentication.RequestedAudience).toBe(
            "ps4-prod_8",
        )
    })

    it("recognises the game client", () => {
        const proxied = mockRequestWithJwt()
        proxied.headers["x-hs-peer"] = "loopback"
        expect(isPs5GameRequest(proxied as any)).toBe(true)

        const direct = mockRequestWithJwt()
        direct.headers["user-agent"] = "hitman6/6.0/sceCURL"
        expect(isPs5GameRequest(direct as any)).toBe(true)

        const browser = mockRequestWithJwt()
        browser.headers["user-agent"] = "Mozilla/5.0"
        expect(isPs5GameRequest(browser as any)).toBe(false)
    })
})

describe("external_psn login", () => {
    const pId = "00000000-0000-0000-0000-000000000047"

    const getExternalUserData = vi
        .spyOn(databaseHandler, "getExternalUserData")
        .mockResolvedValue(pId)
    vi.spyOn(databaseHandler, "loadUserData")
        // @ts-expect-error This is okay.
        .mockResolvedValue(undefined)
    vi.spyOn(databaseHandler, "getUserData").mockReturnValue(<UserProfile>{
        Extensions: {},
    })
    const writeNewUserData = vi
        .spyOn(databaseHandler, "writeNewUserData")
        .mockReturnValue(undefined)

    beforeEach(() => {
        vi.clearAllMocks()
    })

    it("logs in, links the PSN account and contacts nobody", async () => {
        const post = vi.spyOn(axios, "post")
        const get = vi.spyOn(axios, "get")

        const request = mockRequestWithJwt<never, any>()
        request.body = {
            grant_type: "external_psn",
            psn_userid: "1000000000000000001",
            psn_onlineid: "Player1",
            product_id: "PPSA16387",
            authcode: "hitman-ps5-local",
            gs: "ps4-prod_8",
            pId,
        }

        const res = await handleOAuthToken(request)

        expect(getExternalUserData).toHaveBeenCalledWith(
            "1000000000000000001",
            "psnids",
            "h3",
        )
        expect(post).not.toHaveBeenCalled()
        expect(get).not.toHaveBeenCalled()
        expect(writeNewUserData).toHaveBeenCalled()

        const token = verify(
            (res as OAuthTokenResponse).access_token,
            JWT_SECRET,
            { complete: true },
        ).payload as any

        expect(token.unique_name).toBe(pId)
        expect(token.platform).toBe("psn")
        expect(token.pis).toBe(PSN_NAMESPACE_H3)
        expect(token.userid).toBe("1000000000000000001")
    })

    it("refuses a login without a PSN account id", async () => {
        const request = mockRequestWithJwt<never, any>()
        request.body = { grant_type: "external_psn", pId }

        expect(await handleOAuthToken(request)).toBe(error400)
    })
})

describe("event replay", () => {
    const event = (id?: string) =>
        <ClientToServerEvent>{
            Name: "Kill",
            Value: {},
            ContractSessionId: "s",
            ContractId: "c",
            Timestamp: 1,
            Id: id,
        }

    it("processes an event id once per session", () => {
        const session = {} as ContractSession
        const other = {} as ContractSession

        expect(isReplayedEvent(session, event("a"))).toBe(false)
        expect(isReplayedEvent(session, event("a"))).toBe(true)
        expect(isReplayedEvent(session, event("b"))).toBe(false)
        expect(isReplayedEvent(other, event("a"))).toBe(false)
    })

    it("never treats events without an id as replays", () => {
        const session = {} as ContractSession

        expect(isReplayedEvent(session, event())).toBe(false)
        expect(isReplayedEvent(session, event())).toBe(false)
    })
})

describe("isInPs5Repository", () => {
    const item = (Type: string, RepositoryId?: string) =>
        ({ Type, Properties: { RepositoryId } }) as any
    const write = (dir: string, ids: string[]) =>
        writeFileSync(join(dir, "pkg.ids.json"), JSON.stringify(ids))

    it("hides loadout items the game's repository doesn't have", () => {
        const dir = mkdtempSync(join(tmpdir(), "ps5repo-"))
        write(dir, ["5b427c22-3908-4695-80da-451fb0dcfe22"])
        vi.spyOn(flags, "getFlag").mockReturnValue(join(dir, "pkg.rpkg"))

        expect(
            isInPs5Repository(
                item("gear", "5B427C22-3908-4695-80DA-451FB0DCFE22"),
            ),
        ).toBe(true)
        expect(isInPs5Repository(item("weapon", "af703f3f"))).toBe(false)
        expect(isInPs5Repository(item("disguise", "705743c4"))).toBe(false)
    })

    it("leaves everything else alone", () => {
        const dir = mkdtempSync(join(tmpdir(), "ps5repo-"))
        write(dir, [])
        vi.spyOn(flags, "getFlag").mockReturnValue(join(dir, "pkg.rpkg"))

        expect(isInPs5Repository(item("access", "b947c2dc"))).toBe(true)
        expect(isInPs5Repository(item("gear"))).toBe(true)
    })

    it("shows everything until a package has been built", () => {
        const dir = mkdtempSync(join(tmpdir(), "ps5repo-"))
        vi.spyOn(flags, "getFlag").mockReturnValue(join(dir, "pkg.rpkg"))

        expect(isInPs5Repository(item("gear", "5b427c22"))).toBe(true)
    })
})

describe("challengeIsInPs5Game", () => {
    const items: Record<string, any> = {
        SUIT_IN_GAME: { Type: "disguise", Properties: { RepositoryId: "aaaa" } },
        SPEEDRUNNER: { Type: "disguise", Properties: { RepositoryId: "732453d7" } },
        LOCATION_UNLOCK: { Type: "location", Properties: { RepositoryId: "bbbb" } },
    }
    const byId = (id: string) => items[id]

    it("leaves out a challenge whose reward the game doesn't have", () => {
        const dir = mkdtempSync(join(tmpdir(), "ps5chal-"))
        writeFileSync(join(dir, "pkg.ids.json"), JSON.stringify(["aaaa"]))
        vi.spyOn(flags, "getFlag").mockReturnValue(join(dir, "pkg.rpkg"))

        expect(challengeIsInPs5Game(["SPEEDRUNNER"], byId)).toBe(false)
        expect(challengeIsInPs5Game(["SUIT_IN_GAME", "SPEEDRUNNER"], byId)).toBe(false)
        expect(challengeIsInPs5Game(["SUIT_IN_GAME"], byId)).toBe(true)
        // no drops, unknown drops and non-loadout drops keep the challenge
        expect(challengeIsInPs5Game([], byId)).toBe(true)
        expect(challengeIsInPs5Game(undefined, byId)).toBe(true)
        expect(challengeIsInPs5Game(["NOT_AN_UNLOCKABLE"], byId)).toBe(true)
        expect(challengeIsInPs5Game(["LOCATION_UNLOCK"], byId)).toBe(true)
    })

    it("keeps every challenge until a package has been built", () => {
        const dir = mkdtempSync(join(tmpdir(), "ps5chal-"))
        vi.spyOn(flags, "getFlag").mockReturnValue(join(dir, "pkg.rpkg"))

        expect(challengeIsInPs5Game(["SPEEDRUNNER"], byId)).toBe(true)
    })
})
