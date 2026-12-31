# Keep the SAP session modules apart from SessionDirectory

Status: accepted, 2026-12-31

An architecture review proposed folding `SAPSessionList.h`,
`SAPSessionTimeout.h` and `SAPToDirectory.h` into `SessionDirectory`, as
pass-through helpers. They are not folded:

- `SAPSessionList` holds what `SAPListener` has heard over SAP (RFC 2974: news
  or repeat, overtaken versions, withdrawal). `SessionDirectory` holds sessions
  from every discovery route. Merged, the directory would carry rules that only
  one route has.
- `SAPSessionTimeout` is one rule with two users, the list and the directory.
- `offerAnnouncement` is one translation with two callers, the driver and the
  applications' discovery bridge.
