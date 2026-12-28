import { readFileSync } from "fs"
import { describe, expect, it } from "vitest"
import {
    brand,
    CREDIT,
    SERVER_NAME,
    SERVER_URL,
} from "../../components/ps5/branding"

describe("the name this server shows, and whose work it is", () => {
    it("shows its own name in the interface", () => {
        expect(brand("Peacock knows this. The Peacock Project.")).toBe(
            `${SERVER_NAME} knows this. ${SERVER_NAME}.`,
        )
    })

    it("leaves a credit, a copyright line and a link alone", () => {
        for (const text of [
            CREDIT,
            "Copyright (C) 2021-2026 The Peacock Project Team",
            "https://github.com/thepeacockproject/Peacock",
        ])
            expect(brand(text)).toBe(text)

        expect(brand(`Peacock settings. ${CREDIT}`)).toBe(
            `${SERVER_NAME} settings. ${CREDIT}`,
        )
    })

    it("credits Peacock and links the source where the game shows it", () => {
        const terms = readFileSync("../static/PrivacyPolicy.json", "utf8")

        expect(terms).toContain(CREDIT)
        expect(terms).toContain("https://github.com/thepeacockproject/Peacock")
        expect(terms).toContain("not affiliated with or endorsed by")
        expect(terms).toContain(SERVER_URL)
        expect(readFileSync("../components/menus/hub.ts", "utf8")).toContain(
            "built on Peacock",
        )
    })
})
