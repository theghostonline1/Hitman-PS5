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
 * The name and link this server shows in game. It is an independent derivative and is not
 * affiliated with The Peacock Project, so the game never presents it under that name, and it says
 * whose work it is built on ({@link CREDIT}, on the hub tile and in the online terms). The source
 * (AGPL-3.0, with the upstream copyright notices) is at {@link SERVER_URL}.
 */
export const SERVER_NAME = "Hitman PS5"
export const SERVER_URL = "https://github.com/theghostonline1/Hitman-PS5"

export const CREDIT =
    "Built on Peacock by The Peacock Project and its contributors, AGPL-3.0"

/**
 * Replaces the upstream project name in text shown to players. Translated forms first, then the
 * bare name. A credit, a copyright line and a link stay what they are: only the name of this
 * server is ours.
 */
export function brand(text: string): string {
    return text
        .split(/(Built on Peacock[^\n]*|Copyright[^\n]*|https?:\/\/\S+)/)
        .map((part, i) => (i % 2 ? part : rename(part)))
        .join("")
}

function rename(text: string): string {
    return text
        .replace(
            /The Peacock Project|Le projet Peacock|Сервер Peacock/g,
            SERVER_NAME,
        )
        .replace(/(?<![A-Za-z])Peacock(?![A-Za-z])/g, SERVER_NAME)
}
