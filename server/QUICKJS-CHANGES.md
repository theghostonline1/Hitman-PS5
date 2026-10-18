# Changes to the vendored QuickJS-ng

QuickJS-ng v0.16.2 (MIT, https://github.com/quickjs-ng/quickjs, tag v0.16.2) is vendored in
`third_party/quickjs` without its tests, examples and test262 data.

One change, in `quickjs.c` `getTimezoneOffset()`: `struct tm` is zeroed before `localtime_r()`.
The PS5 payload SDK's libc does not set `tm_gmtoff`, so the offset was read from uninitialised
memory and every `Date` local-time call gave a different hour. With it zeroed the console uses
UTC; platforms that set `tm_gmtoff` behave as before.
