// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 theghostonline
// HITMAN 3 Online: what the shared app needs to know about this server (tools/stamp.py copies it in).
export const GAME = {
  id: 'hitman',
  name: 'HITMAN 3 Online',
  word: 'HITMAN',
  repo: 'Hitman-PS5',
  // Whose work the server is built on: first in Settings, about (AGPL-3.0).
  credit: 'Built on Peacock by The Peacock Project and its contributors, AGPL-3.0 (github.com/thepeacockproject/Peacock). Not affiliated with or endorsed by them.',
  report: 'hitman',
  version: '0.5.2',
  app: '0.5.3',  // the app's own version, when only the app changed since the server's
  colors: {accent: '#d0232b', hi: '#ff5a5f', deep: '#6e0f14', tint: '#ffc2c4', onAccent: '#ffffff',
    wash: ['#e3313a', '#7a1118'], ink: '#0e0909', panel: '#1b1112', raised: '#251718', lifted: '#311e20',
    line: '#432a2c', muted: '#a8999a', soft: '#e4d6d7', snow: '#f8f2f2'},
  server: {name: 'hitman-server', port: 8000, slot: 'hitman-server'},
  // Peacock on this console: hitman-server's watchdog starts it, the app only watches it.
  backend: {name: 'hitman-qjs', port: 8411, slot: 'hitman-qjs', ping: '/__qjs/ping', label: 'Peacock'},
  titles: [
    {id: 'PPSA16387', label: 'HITMAN World of Assassination'},
    {id: 'PPSA16388', label: 'HITMAN World of Assassination (USA)'},
    {id: 'PPSA02124', label: 'HITMAN 3 (USA disc)'},
  ],
  builds: ['01.017.000', '01.041.000'],
  // 01.038.000 dumps carry the 01.041 game.
  buildNote: {'01.038.000': 'carries the 01.041 game'},
  state: {key: 'onlineState', label: 'Online state', online: /^(39|4\d)\b|CONNECTED|PROFILE_SYNCHRONIZED|EVENTS_RETRIEVED/},
  problems: [
    {key: 'connect', label: 'Can\'t connect', icon: 'globe'},
    {key: 'missing', label: 'Missing pictures, gear or text', icon: 'image'},
    {key: 'crash', label: 'The game crashes', icon: 'warning'},
    {key: 'start', label: 'The server doesn\'t start', icon: 'power'},
    {key: 'other', label: 'Something else', icon: 'question'},
  ],
  // Extra files for a report, from the backend's data folder (hitman-qjs /__file).
  extraFiles: [
    {name: 'qjs.log', from: 'backend', log: 'current', label: 'Peacock log'},
    {name: 'qjs-previous.log', from: 'backend', log: 'previous', label: 'Peacock log, run before'},
    {name: 'ps5pkg-status.json', from: 'backend', file: 'ps5/ps5pkg-status.json', label: 'Resource package'},
  ],
  knownEboots: {},
};
