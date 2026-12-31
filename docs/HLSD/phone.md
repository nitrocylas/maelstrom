# Phone

Slicing and printing from the phone through the PC. Maelstrom serves the page and does all the work.

Since version 2.0 the Android app reaches the printers by itself and opens this page only for slicing. It reuses the
files in `resources/web/phone`: `Fleet.alone` is set there when no PC is behind the page.

## Parts

| | |
|---|---|
| `GUI/Phone/PhoneHost` | Ties it to the service, the jobs and the notifications. Everything that touches them runs on the UI thread |
| `GUI/Phone/PhoneServer` | HTTP on 127.0.0.1:13640, one thread, answers can come later |
| `GUI/Phone/PhoneAccess` | Pairing codes and keys. `phones.json` only holds hashes |
| `GUI/Phone/PhoneFiles` | The project files a phone may see: Desktop, Downloads, Documents and the lately opened ones |
| `GUI/Phone/PhoneAlerts` | The last alerts, numbered by the clock so the numbers keep rising after a restart |
| `GUI/Phone/PhoneCameras` | Single pictures, one worker per camera, let go after 20 s |
| `GUI/Phone/PhoneSharing` | `tailscale serve`, never `funnel` |
| `resources/web/phone` | The page. Shares `dom.js`, `format.js` and the colours with Fleet |

It is off until he turns it on in the Fleet page's Phone window.

## Rules

- **Secrets.** Neither access codes nor the printers' addresses and serial numbers are in any answer. Keys and codes are never logged.
- **Old taps.** `printer.control` carries the job, progress and state he saw, and is refused when the printer is on something else.
- **Levelling.** Only when the phone says so, and never on the Creator.
- **Printing.** Nothing starts without a tap on Print and a second one on the question after it.

## API

Everything but the page and `/api/pair` needs `Authorization: Bearer <key>`, else 401. A failed action is a 200 with `error`.

| | |
|---|---|
| `POST /api/pair` | `{code, name}` gives `{key}` |
| `GET /api/state` | `{printers, jobs, notes, recent, project, check, opening, pc_asks}` |
| | `project` adds `made_for` (the printer preset in Prepare) and `not_for` (ids of the printers it can't go to) |
| `GET /api/news?after=<id>` | Waits up to 50 s for an alert: `{now, alerts: [{id, printer, title, body, warning}], running}`. 0 starts from now |
| `GET /api/camera?printer=` | One JPEG |
| `GET /api/picture?printer=` or `?job=` | A PNG of the print, or of the job in review |
| `GET /api/files?folder=` or `?find=` | Folders and project files |
| `GET /api/spools` | The filament each brand knows |
| `POST /api/do` | `{type, ...}`: `job.*` and `queue.*` as in fleet.md, `printer.control/light/adjust/spool`, `file.open {path}`, `watch.ignore {id}`, `job.dismiss {printer}` |

## Checks

`tests/slic3rutils/test_phone.cpp`, `tools/check_phone.mjs` (the page against a pretend PC) and
`tools/check_phone_app.py` (a hidden Maelstrom with pretend printers, from pairing to printing).
