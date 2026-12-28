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

// Updates from the project's releases, started from the hub's Hitman PS5 tile. Both payloads go to
// the console through Payload Manager: hitman-server (game patch + proxy) and hitman-qjs (this
// server, Peacock running on the console). Each new instance takes over from the running one, so
// hitman-qjs is started last: it replaces the process doing the update after that saved its
// profiles. A release backend for a computer (one with a VERSION file) is still replaced from its
// OS's zip when the release has one. Assets are checked against the release's SHA256SUMS (or the
// per-asset digests GitHub gives).

import axios from "axios"
import { createHash } from "crypto"
import { execFileSync } from "child_process"
import {
    cpSync,
    existsSync,
    mkdirSync,
    readdirSync,
    readFileSync,
    rmSync,
    statSync,
    writeFileSync,
} from "fs"
import { join } from "path"
import type { NextFunction, Request, Response } from "express"
import { commandService } from "../commandService"
import { log, LogLevel } from "../loggingInterop"
import { isPs5GameRequest } from "./ps5Platform"
import { getFlag } from "../flags"

const PM_PORT = 8084
const PAYLOAD_PORT = 8000
const PM_DIR = "/data/pldmgr/payloads/local"
// Running on the console itself (hitman-qjs): Payload Manager and hitman-server are local.
const ON_CONSOLE = process.platform === "freebsd"
const HERE = process.cwd()
const VERSION_FILE = join(HERE, "VERSION")
const WORK = join(HERE, "update")
// Kept on a backend update: the user's settings and data, and the running Node binary.
const KEEP = new Set([
    "config.ini",
    "options.ini",
    "ps5-ip.txt",
    "userdata",
    "contractSessions",
    "contracts",
    "ps5",
    "images",
    "plugins",
    "logs",
    "update",
    "node",
])

type Phase =
    | "idle"
    | "checking"
    | "current"
    | "available"
    | "updating"
    | "done"
    | "failed"

interface Asset {
    url: string
    size: number
    sha256: string
}

const state: {
    phase: Phase
    latest?: string
    payload?: string
    message: string
} = { phase: "idle", message: "" }

let ps5Ip: string | undefined
let release: { version: string; assets: Record<string, Asset> } | undefined

/** The console's address, from the game requests its payload forwards. */
export function ps5UpdaterTrackConsole(
    req: Request,
    _res: Response,
    next: NextFunction,
): void {
    if (isPs5GameRequest(req)) {
        const ip = req.socket.remoteAddress?.replace(/^::ffff:/, "")
        if (ip && ip !== "127.0.0.1" && ip !== "::1") ps5Ip = ip
    }

    next()
}

function consoleIp(): string | undefined {
    if (ON_CONSOLE) return "127.0.0.1"
    if (ps5Ip) return ps5Ip
    const file = join(HERE, "ps5-ip.txt")
    return existsSync(file)
        ? readFileSync(file, "utf8").trim() || undefined
        : process.env.PS5_HOST
}

function backendVersion(): string | undefined {
    return existsSync(VERSION_FILE)
        ? readFileSync(VERSION_FILE, "utf8").trim() || undefined
        : undefined
}

function parts(version: string): number[] {
    return version
        .replace(/^v/i, "")
        .split(/[.-]/)
        .map((p) => parseInt(p, 10) || 0)
}

function isNewer(tag: string, current: string): boolean {
    const a = parts(tag)
    const b = parts(current)

    for (let i = 0; i < Math.max(a.length, b.length); i++) {
        if ((a[i] || 0) !== (b[i] || 0)) return (a[i] || 0) > (b[i] || 0)
    }

    return false
}

function backendAsset(version: string): string | undefined {
    const os =
        process.platform === "win32"
            ? "windows"
            : process.platform === "darwin"
              ? "macos"
              : process.platform === "linux"
                ? "linux"
                : undefined
    return os && `hitman-ps5-backend-${version}-${os}-${process.arch}.zip`
}

async function payloadVersion(ip: string): Promise<string | undefined> {
    try {
        const r = await axios.get(`http://${ip}:${PAYLOAD_PORT}/healthz`, {
            timeout: 3000,
        })
        return r.data?.version
    } catch {
        return undefined
    }
}

function feed(): string {
    return String(getFlag("ps5UpdateFeed") || "")
}

async function check(): Promise<void> {
    state.phase = "checking"
    const { data } = await axios.get(feed(), {
        timeout: 15000,
        headers: { Accept: "application/json", "User-Agent": "Hitman-PS5" },
    })
    const version = String(data.tag_name || "").replace(/^v/i, "")
    const assets: Record<string, Asset> = {}
    const listed: Record<string, { url: string; size: number }> = {}

    for (const a of data.assets || []) {
        listed[a.name] = { url: a.browser_download_url, size: a.size }
        const sha = /^sha256:([0-9a-f]{64})$/i.exec(a.digest || "")
        if (sha)
            assets[a.name] = {
                url: a.browser_download_url,
                size: a.size,
                sha256: sha[1].toLowerCase(),
            }
    }

    // Forgejo releases have no per-asset digest: the release's SHA256SUMS lists them.
    if (listed["SHA256SUMS"]) {
        const { data: sums } = await axios.get(listed["SHA256SUMS"].url, {
            timeout: 15000,
            responseType: "text",
            headers: { "User-Agent": "Hitman-PS5" },
        })
        for (const line of String(sums).split(/\r?\n/)) {
            const m = /^([0-9a-f]{64})\s+\*?(.+)$/i.exec(line.trim())
            if (m && listed[m[2]] && !assets[m[2]])
                assets[m[2]] = { ...listed[m[2]], sha256: m[1].toLowerCase() }
        }
    }

    release = { version, assets }
    const ip = consoleIp()
    state.payload = ip ? await payloadVersion(ip) : undefined
    state.latest = version
    const backend = backendVersion()
    const newer =
        (state.payload !== undefined && isNewer(version, state.payload)) ||
        (backend !== undefined && isNewer(version, backend))
    state.phase = newer ? "available" : "current"
    state.message = newer
        ? `Version ${version} is available. Select this tile again to install it.`
        : `Hitman PS5 is up to date (${version}).`
}

async function download(asset: Asset): Promise<Buffer> {
    const { data } = await axios.get(asset.url, {
        responseType: "arraybuffer",
        timeout: 600000,
        maxContentLength: 512 * 1024 * 1024,
    })
    const buf = Buffer.from(data)
    const sha = createHash("sha256").update(buf).digest("hex")
    if (buf.length !== asset.size || sha !== asset.sha256) {
        throw new Error(`${asset.url} did not match its SHA-256`)
    }

    return buf
}

async function uploadPayload(ip: string, name: string, elf: Buffer): Promise<void> {
    const pm = `http://${ip}:${PM_PORT}`
    const headers = { "X-PLDMGR-Request": "1", Origin: pm }
    const exists = await axios
        .get(`${pm}/manage:check?filename=${name}`, { headers, timeout: 5000 })
        .then((r) => JSON.stringify(r.data).includes('"file_exists":true'))
    await axios.post(
        `${pm}/manage:upload?filename=${name}&mode=${exists ? "replace" : "new"}`,
        elf,
        {
            headers: { ...headers, "Content-Type": "application/octet-stream" },
            timeout: 300000,
            maxBodyLength: Infinity,
        },
    )
}

async function loadPayload(ip: string, name: string): Promise<void> {
    const pm = `http://${ip}:${PM_PORT}`
    const base = name.replace(/\.elf$/, "")
    await axios.post(`${pm}/loadpayload:${PM_DIR}/${base}/${name}`, undefined, {
        headers: { "X-PLDMGR-Request": "1", Origin: pm },
        timeout: 30000,
    })
}

async function installPayload(version: string, ip: string): Promise<void> {
    const server = release!.assets[`hitman-server-${version}.elf`]
    if (!server) throw new Error(`the release has no hitman-server-${version}.elf`)
    const qjs = release!.assets[`hitman-qjs-${version}.elf`]
    // Everything is downloaded and checked before anything on the console changes.
    const serverElf = await download(server)
    const qjsElf = qjs ? await download(qjs) : undefined
    await uploadPayload(ip, "hitman-server.elf", serverElf)
    if (qjsElf) await uploadPayload(ip, "hitman-qjs.elf", qjsElf)
    await loadPayload(ip, "hitman-server.elf")

    let started = false
    for (let i = 0; i < 40 && !started; i++) {
        await new Promise((r) => setTimeout(r, 500))
        started = (await payloadVersion(ip)) === version
    }
    if (!started) throw new Error(`the console did not start hitman-server ${version}`)

    if (qjsElf) {
        log(LogLevel.INFO, `Starting hitman-qjs ${version}; it replaces this server once it has saved.`, "ps5")
        state.phase = "done"
        state.message = `Updated to ${version}. Restart the game.`
        await loadPayload(ip, "hitman-qjs.elf")
    }
}

function contentOf(dir: string): string {
    const entries = readdirSync(dir)
    return entries.length === 1 && statSync(join(dir, entries[0])).isDirectory()
        ? contentOf(join(dir, entries[0]))
        : dir
}

async function installBackend(version: string): Promise<void> {
    const name = backendAsset(version)
    const asset = name && release!.assets[name]
    if (!asset) throw new Error(`the release has no backend zip for this system`)
    rmSync(WORK, { recursive: true, force: true })
    mkdirSync(join(WORK, "unpacked"), { recursive: true })
    const zip = join(WORK, name)
    writeFileSync(zip, await download(asset))

    // bsdtar reads zips on Windows 10+ and macOS; Linux has unzip.
    if (process.platform === "linux") {
        execFileSync("unzip", ["-q", "-o", zip, "-d", join(WORK, "unpacked")])
    } else {
        execFileSync("tar", ["-xf", zip, "-C", join(WORK, "unpacked")])
    }

    const staged = contentOf(join(WORK, "unpacked"))
    if (!existsSync(join(staged, "chunk0.js"))) {
        throw new Error(`${name} has no chunk0.js`)
    }

    for (const entry of readdirSync(staged)) {
        if (KEEP.has(entry)) continue
        cpSync(join(staged, entry), join(HERE, entry), {
            recursive: true,
            force: true,
        })
    }

    writeFileSync(VERSION_FILE, version)
    rmSync(WORK, { recursive: true, force: true })
}

async function update(): Promise<void> {
    const version = release!.version
    const ip = consoleIp()
    const done: string[] = []
    state.phase = "updating"
    state.message = `Installing ${version}...`

    const running = ip && (await payloadVersion(ip))
    if (ip && running && isNewer(version, running)) {
        await installPayload(version, ip)
        done.push("console payload")
    }

    const backend = backendVersion()
    const name = backendAsset(version)
    if (backend !== undefined && isNewer(version, backend) && name && release!.assets[name]) {
        await installBackend(version)
        done.push("server")
    }

    state.phase = "done"
    state.message = done.includes("server")
        ? `Updated ${done.join(" and ")} to ${version}. Restart the server on your computer, then restart the game.`
        : !ON_CONSOLE && backend !== undefined && done.length
          ? `Updated the console to ${version}. The server now runs on the PS5 itself: see the release notes to move your profile there.`
          : `Updated ${done.join(" and ") || "nothing"} to ${version}. Restart the game.`
}

function run(task: () => Promise<void>): void {
    task().catch((e) => {
        state.phase = "failed"
        state.message = `Update failed: ${(e as Error).message}`
        log(LogLevel.ERROR, state.message, "ps5")
    })
}

/** Tile accept: check first, install when a newer release is known. */
function commandUpdate(): typeof state {
    if (state.phase === "available") run(update)
    else if (state.phase !== "checking" && state.phase !== "updating")
        run(check)
    return { ...state }
}

/** Hub tile text for the current updater state. */
export function ps5UpdaterTile(): { header: string; title: string } {
    const v = state.payload ?? backendVersion()
    const header = v ? `Hitman PS5 ${v}` : "Hitman PS5"
    switch (state.phase) {
        case "checking":
            return { header, title: "Checking for updates..." }
        case "current":
            return { header, title: "Up to date" }
        case "available":
            return { header, title: `Install update ${state.latest}` }
        case "updating":
            return { header, title: "Updating..." }
        case "done":
            return { header, title: "Updated: restart the game" }
        case "failed":
            return { header, title: "Update failed, try again" }
        default:
            return { header, title: "Check for updates" }
    }
}

export function ps5UpdaterMessage(): string {
    return state.message
}

export function initializePs5Updater(): void {
    commandService.handleCommandMap(
        "Ps5Updater",
        new Map([["ps5Update", () => commandUpdate()]]),
    )
}

function modalText(): string {
    switch (state.phase) {
        case "available":
            return `Installing Hitman PS5 ${state.latest}. Keep the game open; this tile shows when it's done.`
        case "updating":
        case "checking":
            return state.message || "Working on it. This tile shows the result."
        case "done":
            return state.message
        default:
            return "Checking for a new Hitman PS5 release. Leave and return to the hub to see the result on this tile."
    }
}

/** The dashboard with its Hitman PS5 tile turned into the updater. */
export function ps5DashboardWithUpdater<T>(dashboard: T): T {
    const copy = structuredClone(dashboard)
    const { header, title } = ps5UpdaterTile()

    const visit = (node: unknown): void => {
        if (Array.isArray(node)) return node.forEach(visit)
        if (!node || typeof node !== "object") return
        const n = node as Record<string, any>

        if (n.data?.header === "$loc UI_PEACOCK_POWERED_BY" && n.actions) {
            n.data.header = header
            n.data.title = title
            n.data.icon = "arrowright"
            n.actions.accept = [
                {
                    ioiaccount: {
                        mode: "submit-email",
                        email: "peacock:ps5Update",
                    },
                },
                {
                    "show-modal": {
                        config: {
                            view: "menu3.modal.ModalDialogGeneric",
                            buttons: [{ label: "OK", type: "cancel" }],
                            data: {
                                dialogWidth: 768,
                                frameheightmax: 600,
                                information: [{ description: modalText() }],
                            },
                        },
                    },
                },
            ]
            const headline =
                n.actions.select?.["replace-children"]?.children?.[0]?.data
            if (headline) {
                headline.header = header
                headline.title = title
                headline.typeicon = "arrowright"
            }
            return
        }

        Object.values(n).forEach(visit)
    }

    visit(copy)
    return copy
}
