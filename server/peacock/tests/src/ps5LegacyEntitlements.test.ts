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

import { describe, expect, it, vi } from "vitest"
import {
    legacyEntitlement,
    ps5LegacyEntitlements,
    withLegacyEntitlements,
} from "../../components/ps5/ps5Router"

describe("01.017 legacy entitlements", () => {
    it("maps the H1 and H2 locations and leaves the rest", () => {
        expect(legacyEntitlement("LOCATION_PARIS")).toBe("H1_LEGACY_STANDARD")
        expect(legacyEntitlement("LOCATION_NORTHSEA")).toBe("H2_LEGACY_STANDARD")
        expect(legacyEntitlement("LOCATION_GREEDY")).toBe("LOCATION_GREEDY")
        expect(legacyEntitlement("LOCATION_PARIS_NIGHT")).toBe(
            "LOCATION_PARIS_NIGHT",
        )
    })

    it("rewrites Entitlements lists in a copy, deduplicated", () => {
        const shared = {
            children: {
                LOCATION_PARIS: {
                    Properties: { Entitlements: ["LOCATION_PARIS"] },
                },
            },
            Metadata: {
                Location: "LOCATION_PARIS",
                Entitlements: ["LOCATION_PARIS", "LOCATION_COASTALTOWN", "H3"],
            },
        }
        const out = withLegacyEntitlements(shared)
        expect(out).not.toBe(shared)
        expect(out.Metadata.Entitlements).toEqual(["H1_LEGACY_STANDARD", "H3"])
        expect(out.Metadata.Location).toBe("LOCATION_PARIS")
        expect(out.children.LOCATION_PARIS.Properties.Entitlements).toEqual([
            "H1_LEGACY_STANDARD",
        ])
        expect(shared.Metadata.Entitlements[0]).toBe("LOCATION_PARIS")
    })

    it("returns the same object when nothing maps", () => {
        const body = { Entitlements: ["LOCATION_GREEDY"] }
        expect(withLegacyEntitlements(body)).toBe(body)
    })

    it("only applies to the PS5 01.017 build", () => {
        const run = (headers: Record<string, string>) => {
            const sent: unknown[] = []
            const res = { json: (b: unknown) => sent.push(b) } as any
            const req = {
                header: (n: string) => headers[n.toLowerCase()],
            } as any
            const next = vi.fn()
            ps5LegacyEntitlements(req, res, next)
            expect(next).toHaveBeenCalled()
            res.json({ Entitlements: ["LOCATION_MIAMI"] })
            return (sent[0] as any).Entitlements[0]
        }
        const ps5 = { "x-hs-peer": "loopback" }
        expect(run({ ...ps5, "x-hs-build": "01.017.000" })).toBe(
            "H2_LEGACY_STANDARD",
        )
        expect(run({ ...ps5, "x-hs-build": "01.017.000 USA" })).toBe(
            "H2_LEGACY_STANDARD",
        )
        expect(run({ ...ps5, "x-hs-build": "01.041.000" })).toBe(
            "LOCATION_MIAMI",
        )
        expect(run({ "x-hs-build": "01.017.000" })).toBe("LOCATION_MIAMI")
    })
})
