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

import { afterAll, beforeAll, beforeEach, describe, expect, it, vi } from "vitest"
import { createServer, Server } from "http"
import type { AddressInfo } from "net"
import axios, { AxiosAdapter } from "axios"
import express from "express"
import { imageFetchingMiddleware } from "../../components/menus/imageHandler"
import { STAND_IN_JPEG } from "../../components/ps5/ps5Pictures"
import * as flags from "../../components/flags"
import * as loggingInterop from "../../components/loggingInterop"

// Asked for by a 01.017.000 game on 2026-11-16: neither the game nor the picture host has them.
const MISSING = [
    "/challenges/profile_challenges/classics_backtobasicssniper.jpg",
    "/challenges/categories/packargentum/argentum_wrapper.jpg",
    "/challenges/categories/packargentum/argentum_foxexploder.jpg",
    "/challenges/wet/rat_hacktilyoudrop.jpg",
    "/challenges/profile_challenges/classics_atietodiefor.jpg",
]
const DOLPHIN = Buffer.from("ffd8ffe0 a picture the host has", "latin1")

describe("pictures the host doesn't have", () => {
    let host: Server
    let menus: Server
    const adapter = axios.defaults.adapter

    const listen = (server: Server) =>
        new Promise<Server>((resolve) => {
            server.listen(0, "127.0.0.1", () => resolve(server))
        })
    const port = (server: Server) => (server.address() as AddressInfo).port

    async function ask(path: string) {
        const res = await fetch(`http://127.0.0.1:${port(menus)}/images${path}`)
        return {
            status: res.status,
            type: res.headers.get("content-type"),
            body: Buffer.from(await res.arrayBuffer()),
        }
    }

    beforeAll(async () => {
        host = await listen(
            createServer((req, res) => {
                if (req.url === "/images/challenges/miami/dolphin.jpg") {
                    res.end(DOLPHIN)
                    return
                }

                res.statusCode = req.url?.includes("broken") ? 503 : 404
                res.end()
            }),
        )
        menus = await listen(
            // @ts-expect-error No type issue is actually here.
            createServer(express().use("/images/", imageFetchingMiddleware)),
        )
        // The real client, sent to the server above instead of the picture host.
        const http = axios.getAdapter("http") as AxiosAdapter
        axios.defaults.adapter = (config) =>
            http({
                ...config,
                url: config.url!.replace(
                    "https://img.rdil.rocks",
                    `http://127.0.0.1:${port(host)}`,
                ),
            })
    })

    afterAll(() => {
        axios.defaults.adapter = adapter
        host.close()
        menus.close()
    })

    beforeEach(() => {
        vi.restoreAllMocks()
        vi.spyOn(flags, "getFlag").mockReturnValue("ONLINE")
    })

    it("are shown as the stand-in, and named in the log once", async () => {
        const log = vi.spyOn(loggingInterop, "log")

        for (const path of [...MISSING, ...MISSING]) {
            const { status, type, body } = await ask(path)
            expect([status, type]).toEqual([200, "image/jpg"])
            expect(body.equals(STAND_IN_JPEG)).toBe(true)
        }

        const lines = log.mock.calls.map(([, line]) => String(line))
        expect(lines).toHaveLength(MISSING.length)

        for (const path of MISSING) {
            expect(lines.filter((line) => line.includes(path))).toHaveLength(1)
        }
    })

    it("have a stand-in the game can decode like the host's own", () => {
        // A baseline JPEG (SOF0) of 693x517, three components.
        const sof = STAND_IN_JPEG.indexOf(Buffer.from([0xff, 0xc0, 0x00, 0x11]))
        expect(STAND_IN_JPEG.subarray(0, 4).toString("hex")).toBe("ffd8ffe0")
        expect(STAND_IN_JPEG.subarray(-2).toString("hex")).toBe("ffd9")
        expect(sof).toBeGreaterThan(0)
        expect(STAND_IN_JPEG.readUInt16BE(sof + 5)).toBe(517)
        expect(STAND_IN_JPEG.readUInt16BE(sof + 7)).toBe(693)
        expect(STAND_IN_JPEG[sof + 9]).toBe(3)
    })

    it("stay missing when they are logos drawn over a tile", async () => {
        expect((await ask("/livetile/dlc/none_wide_logo.png")).status).toBe(404)
    })

    it("are told apart from a host that has trouble, and from pictures it has", async () => {
        expect((await ask("/challenges/broken.jpg")).status).toBe(500)
        const there = await ask("/challenges/miami/dolphin.jpg")
        expect([there.status, there.type]).toEqual([200, "image/jpg"])
        expect(there.body.equals(DOLPHIN)).toBe(true)
    })
})
